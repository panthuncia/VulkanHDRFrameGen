#pragma once

#include "Common.h"

class Log
{
public:
	static void Initialize(const std::filesystem::path& directory);
	static void Write(std::string_view level, std::string_view message);

	template <class... Args>
	static void Info(std::format_string<Args...> format, Args&&... args)
	{
		Write("info", std::format(format, std::forward<Args>(args)...));
	}

	template <class... Args>
	static void Warn(std::format_string<Args...> format, Args&&... args)
	{
		Write("warn", std::format(format, std::forward<Args>(args)...));
	}

	template <class... Args>
	static void Error(std::format_string<Args...> format, Args&&... args)
	{
		Write("error", std::format(format, std::forward<Args>(args)...));
	}

private:
	static std::mutex mutex;
	static std::ofstream file;
};
