#include "Common.h"

#include "DxvkRuntime.h"
#include "Log.h"
#include "Mode.h"
#include "Renderer.h"
#include "StreamlineD3D12.h"
#include "StreamlineVulkan.h"

#include <imgui.h>
#include <imgui_impl_win32.h>
#include <shellapi.h>
#include <dbghelp.h>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(
	HWND window, UINT message, WPARAM wParam, LPARAM lParam);

namespace
{
	constexpr wchar_t kWindowClass[] = L"VulkanHDRFrameGenSample";
	struct AppState
	{
		PresentationMode mode = PresentationMode::Sdr;
		Renderer* renderer = nullptr;
	};

	AppState* appState = nullptr;

	std::filesystem::path ExecutablePath();

	// The Streamline + layer mode faults on roughly one start in six, and the fault
	// never reproduces under a debugger -- attaching one slows startup enough to hide
	// the race. Write a minidump from inside the process instead, so the crash can be
	// analysed post mortem from an ordinary run.
	LONG CALLBACK WriteCrashDump(EXCEPTION_POINTERS* exception)
	{
		if (!exception || !exception->ExceptionRecord ||
			exception->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION)
			return EXCEPTION_CONTINUE_SEARCH;

		static std::atomic<bool> written{ false };
		if (written.exchange(true))
			return EXCEPTION_CONTINUE_SEARCH;

		const auto path = ExecutablePath().parent_path() / L"crash.dmp";
		const HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr,
			CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (file != INVALID_HANDLE_VALUE) {
			MINIDUMP_EXCEPTION_INFORMATION info{};
			info.ThreadId = GetCurrentThreadId();
			info.ExceptionPointers = exception;
			info.ClientPointers = FALSE;
			MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), file,
				MiniDumpWithThreadInfo, &info, nullptr, nullptr);
			CloseHandle(file);
		}
		return EXCEPTION_CONTINUE_SEARCH;
	}

	std::filesystem::path ExecutablePath()
	{
		std::vector<wchar_t> buffer(512);
		for (;;) {
			const DWORD length = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
			if (!length)
				return {};
			if (length < buffer.size() - 1)
				return std::filesystem::path(std::wstring_view(buffer.data(), length));
			buffer.resize(buffer.size() * 2);
		}
	}

	PresentationMode CommandLineMode()
	{
		int count = 0;
		wchar_t** arguments = CommandLineToArgvW(GetCommandLineW(), &count);
		PresentationMode mode = PresentationMode::Sdr;
		for (int i = 1; arguments && i + 1 < count; ++i)
			if (std::wstring_view(arguments[i]) == L"--mode")
				mode = ParseMode(arguments[++i]);
		if (arguments)
			LocalFree(arguments);
		return mode;
	}

	// Diagnostic override: run any presentation mode through the
	// application-controlled fullscreen-exclusive path, so FSE can be isolated
	// from the HDR10 color space when triaging swapchain-creation failures.
	bool CommandLineFlag(std::wstring_view flag)
	{
		int count = 0;
		wchar_t** arguments = CommandLineToArgvW(GetCommandLineW(), &count);
		bool found = false;
		for (int i = 1; arguments && i < count; ++i)
			if (std::wstring_view(arguments[i]) == flag)
				found = true;
		if (arguments)
			LocalFree(arguments);
		return found;
	}

	void Relaunch(PresentationMode mode)
	{
		const auto executable = ExecutablePath();
		const auto& description = DescribeMode(mode);
		const std::wstring parameters = std::format(L"--mode {}", description.argument);
		if (reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", executable.c_str(),
			parameters.c_str(), executable.parent_path().c_str(), SW_SHOWNORMAL)) <= 32) {
			MessageBoxW(nullptr, L"Could not relaunch the selected mode.", L"DXVK HDR sample", MB_ICONERROR);
			return;
		}
		PostQuitMessage(0);
	}

	LRESULT CALLBACK WindowProcedure(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
	{
		if (ImGui::GetCurrentContext() && ImGui_ImplWin32_WndProcHandler(window, message, wParam, lParam))
			return 1;
		switch (message) {
		case WM_KEYDOWN:
			if (wParam == VK_ESCAPE) {
				DestroyWindow(window);
				return 0;
			}
			if (wParam == 'G' && appState && appState->renderer)
				appState->renderer->ToggleFrameGeneration();
			return 0;
		case WM_CLOSE:
			DestroyWindow(window);
			return 0;
		case WM_DESTROY:
			PostQuitMessage(0);
			return 0;
		default:
			break;
		}
		return DefWindowProcW(window, message, wParam, lParam);
	}
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, wchar_t*, int showCommand)
{
	AddVectoredExceptionHandler(1, &WriteCrashDump);
	try {
		// Monitor rectangles must be physical pixels. A DPI-virtualized
		// borderless window does not cover the output and cannot become eligible
		// for Vulkan fullscreen-exclusive HDR presentation.
		if (!SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2) &&
			GetLastError() != ERROR_ACCESS_DENIED)
			throw std::runtime_error("SetProcessDpiAwarenessContext failed");

		const auto executable = ExecutablePath();
		const auto directory = executable.parent_path();
		Log::Initialize(directory);
		const PresentationMode mode = CommandLineMode();
		const ModeDescription& description = DescribeMode(mode);
		Log::Info("Starting mode {}", static_cast<int>(mode));

		// DXVK documents fullscreen-exclusive opt-in as required for HDR on
		// Windows. In particular, NVIDIA's composited Vulkan path can expose HDR
		// surface formats but still interpret their signal incorrectly. Keep this
		// scoped to the Vulkan WSI tests, including the all-Vulkan Streamline mode.
		const bool forceApplicationFse = CommandLineFlag(L"--app-fse");
		const bool applicationControlledFse = UsesApplicationControlledFse(mode) || forceApplicationFse;
		// --app-fse also needs the borderless output-covering window, otherwise the
		// swapchain can never be eligible for fullscreen-exclusive in the first place.
		// --windowed forces an ordinary decorated window instead, to test whether a
		// presentation path still delivers HDR without any fullscreen eligibility.
		const bool forceWindowed = CommandLineFlag(L"--windowed");
		const bool useExclusiveVulkanHdr =
			(UsesFullscreenVulkanWsi(mode) || forceApplicationFse) && !forceWindowed;
		SetEnvironmentVariableW(L"DXVK_CHAIN_FSE", nullptr);
		SetEnvironmentVariableW(L"DXVK_APPLICATION_CONTROLLED_FSE",
			applicationControlledFse ? L"1" : nullptr);
		SetEnvironmentVariableW(L"DXVK_FORCE_HDR10_PRESENT_CONVERSION",
			ForcesHdr10PresentConversion(mode) ? L"1" : nullptr);
		const std::wstring layerPath = (directory / L"runtime").wstring();
		SetEnvironmentVariableW(L"VK_LAYER_PATH",
			UsesDownstreamScRgbLayer(mode) ? layerPath.c_str() : nullptr);
		SetEnvironmentVariableW(L"VK_INSTANCE_LAYERS",
			UsesDownstreamScRgbLayer(mode) ? L"VK_LAYER_VulkanHDRFrameGen_scRGB" : nullptr);
		if (UsesDownstreamScRgbLayer(mode))
			Log::Info("Enabling downstream HDR10 virtual-swapchain to scRGB WSI Vulkan layer");
		// dxvk.allowFse and the borderless window are separate variables, but the
		// mode table couples them. These overrides decouple the two so a dim result
		// can be attributed to one or the other rather than to both at once.
		const bool allowFse = (useExclusiveVulkanHdr || CommandLineFlag(L"--allow-fse"))
			&& !CommandLineFlag(L"--no-allow-fse");
		std::wstring dxvkConfig;
		if (allowFse) {
			dxvkConfig = L"dxvk.allowFse = True";
			std::array<wchar_t, 256> deviceFilter{};
			const DWORD filterLength = GetEnvironmentVariableW(L"CS_VULKAN_DEVICE_FILTER",
				deviceFilter.data(), static_cast<DWORD>(deviceFilter.size()));
			if (filterLength && filterLength < deviceFilter.size()) {
				dxvkConfig += std::format(L"; dxvk.deviceFilter = {}",
					std::wstring_view(deviceFilter.data(), filterLength));
				Log::Info("Vulkan HDR WSI: filtering adapter to '{}'",
					std::filesystem::path(deviceFilter.data()).string());
			}
		}
		SetEnvironmentVariableW(L"DXVK_CONFIG", dxvkConfig.empty() ? nullptr : dxvkConfig.c_str());
		if (useExclusiveVulkanHdr)
			Log::Info("Vulkan HDR WSI: enabling DXVK fullscreen-exclusive HDR support");
		if (applicationControlledFse)
			Log::Warn("Crash diagnostic active: the tested NVIDIA driver access-violates during the application-controlled FSE surface-format query");
		if (ForcesHdr10PresentConversion(mode))
			Log::Info("A/B diagnostic active: forcing DXVK HDR10 PQ -> scRGB -> HDR10 present conversion");

		WNDCLASSEXW windowClass{ sizeof(windowClass) };
		windowClass.style = CS_HREDRAW | CS_VREDRAW;
		windowClass.lpfnWndProc = &WindowProcedure;
		windowClass.hInstance = instance;
		windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
		// A distinctive background makes it unambiguous whether anything from the
		// swapchain reaches the window at all. If the client area shows this colour,
		// nothing was presented; if it shows white, the presented image really is white.
		windowClass.hbrBackground = CommandLineFlag(L"--bg-magenta")
			? CreateSolidBrush(RGB(255, 0, 255))
			: reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
		windowClass.lpszClassName = kWindowClass;
		if (!RegisterClassExW(&windowClass) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
			throw std::runtime_error("RegisterClassExW failed");

		uint32_t renderWidth = 1280;
		uint32_t renderHeight = 720;
		LONG windowX = CW_USEDEFAULT;
		LONG windowY = CW_USEDEFAULT;
		DWORD windowStyle = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
		RECT bounds{ 0, 0, static_cast<LONG>(renderWidth), static_cast<LONG>(renderHeight) };
		if (useExclusiveVulkanHdr) {
			MONITORINFO monitorInfo{ sizeof(monitorInfo) };
			const HMONITOR monitor = MonitorFromPoint({ 0, 0 }, MONITOR_DEFAULTTOPRIMARY);
			if (!GetMonitorInfoW(monitor, &monitorInfo))
				throw std::runtime_error("GetMonitorInfoW failed");
			bounds = monitorInfo.rcMonitor;
			windowX = bounds.left;
			windowY = bounds.top;
			renderWidth = static_cast<uint32_t>(bounds.right - bounds.left);
			renderHeight = static_cast<uint32_t>(bounds.bottom - bounds.top);
			windowStyle = WS_POPUP;
			Log::Info("Vulkan HDR WSI: borderless fullscreen {}x{} at ({}, {})",
				renderWidth, renderHeight, windowX, windowY);
		} else {
			AdjustWindowRect(&bounds, windowStyle, FALSE);
		}
		HWND window = CreateWindowExW(0, kWindowClass, L"DXVK HDR/Streamline Sample",
			windowStyle, windowX, windowY, bounds.right - bounds.left, bounds.bottom - bounds.top,
			nullptr, nullptr, instance, nullptr);
		if (!window)
			throw std::runtime_error("CreateWindowExW failed");
		if (useExclusiveVulkanHdr) {
			// The HWND must be visible and cover the output before Vulkan creates
			// an application-controlled fullscreen-exclusive swapchain.
			ShowWindow(window, showCommand);
			UpdateWindow(window);
			SetForegroundWindow(window);
		}

		DxvkRuntime dxvk;
		std::unique_ptr<FrameGenerationSession> streamline;
		StreamlineVulkan* vulkanStreamline = nullptr;
		if (UsesVulkanStreamline(mode)) {
			auto session = std::make_unique<StreamlineVulkan>(dxvk);
			if (!session->InitializeBeforeVulkan(directory / L"runtime"))
				throw std::runtime_error("Vulkan Streamline initialization failed");
			vulkanStreamline = session.get();
			streamline = std::move(session);
		}

		if (!dxvk.Load(directory / L"runtime"))
			throw std::runtime_error("The bundled DXVK runtime could not be loaded");
		Renderer renderer(dxvk, mode);
		if (CommandLineFlag(L"--no-ui"))
			renderer.SetShowUi(false);
		if (CommandLineFlag(L"--nits")) {
			renderer.SetNitPattern(true);
			Log::Info("Nit validation pattern enabled: neutral patches at known luminances on black");
		}
		if (!renderer.Initialize(renderWidth, renderHeight, nullptr))
			throw std::runtime_error("Renderer initialization failed");
		if (vulkanStreamline && !vulkanStreamline->BindDxvkDevice(renderer.Device()))
			throw std::runtime_error("Could not bind Vulkan Streamline to DXVK");

		if (description.useNativePresenter) {
			auto session = std::make_unique<StreamlineD3D12>(dxvk);
			if (!session->Initialize(directory / L"runtime"))
				throw std::runtime_error("D3D12 Streamline initialization failed");
			streamline = std::move(session);
		}
		renderer.SetStreamline(streamline.get());
		if (!renderer.FinalizePresentation(window))
			throw std::runtime_error("Swapchain/pipeline initialization failed");

		AppState state{ mode, &renderer };
		appState = &state;
		if (!useExclusiveVulkanHdr) {
			ShowWindow(window, showCommand);
			UpdateWindow(window);
			SetForegroundWindow(window);
		}

		MSG message{};
		auto nextFrame = std::chrono::steady_clock::now();
		auto nextTitle = nextFrame;
		bool running = true;
		while (running) {
			while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
				if (message.message == WM_QUIT) {
					running = false;
					break;
				}
				TranslateMessage(&message);
				DispatchMessageW(&message);
			}
			if (!running)
				break;
			if (!renderer.RenderFrame())
				throw std::runtime_error("Rendering/presentation failed");
			if (const auto requestedMode = renderer.ConsumeRequestedMode()) {
				Relaunch(*requestedMode);
				running = false;
				continue;
			}
			if (renderer.ExitRequested()) {
				DestroyWindow(window);
				continue;
			}
			const auto now = std::chrono::steady_clock::now();
			if (now >= nextTitle) {
				const std::wstring title = renderer.WindowStatus();
				SetWindowTextW(window, title.c_str());
				nextTitle = now + std::chrono::milliseconds(500);
			}
			nextFrame += std::chrono::microseconds(16667);
			if (nextFrame > std::chrono::steady_clock::now())
				std::this_thread::sleep_until(nextFrame);
			else
				nextFrame = std::chrono::steady_clock::now();
		}
		appState = nullptr;
		return 0;
	} catch (const std::exception& error) {
		Log::Error("Fatal error: {}", error.what());
		const std::wstring message(error.what(), error.what() + std::strlen(error.what()));
		MessageBoxW(nullptr, message.c_str(), L"DXVK HDR/Streamline Sample", MB_OK | MB_ICONERROR);
		return 1;
	}
}
