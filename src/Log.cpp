#include "Log.h"

#include <cstdio>

std::mutex Log::mutex;
std::ofstream Log::file;

void Log::Initialize(const std::filesystem::path& directory)
{
	std::lock_guard lock(mutex);
	file.open(directory / "VulkanHDRFrameGen.log", std::ios::out | std::ios::trunc);
}

void Log::Write(std::string_view level, std::string_view message)
{
	const auto now = std::chrono::system_clock::now();
	const std::string line = std::format("[{:%H:%M:%S}] [{}] {}\n", now, level, message);
	std::lock_guard lock(mutex);
	OutputDebugStringA(line.c_str());
	std::fwrite(line.data(), 1, line.size(), stdout);
	std::fflush(stdout);
	if (file) {
		file << line;
		file.flush();
	}
}
