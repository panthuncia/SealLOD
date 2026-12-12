#pragma once
// Where the module's CPU components report what a host would log: the module has no logger of its own. A component given an empty
// sink says nothing.

#include <functional>
#include <string>

namespace materials {

	enum class LogLevel { Info, Warn, Error };
	using LogSink = std::function<void(LogLevel, const std::string &)>;

} // namespace materials
