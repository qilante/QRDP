#pragma once

#include <cstdint>
#include <string>

namespace qilantep
{

/**
 * Runtime configuration for the QilanteRDP server.
 *
 * Defaults are deliberately conservative: loopback only, TLS mandatory,
 * credentials mandatory.
 */
struct Config
{
	static constexpr std::uint16_t kDefaultPort = 3390;
	static constexpr std::uint32_t kDefaultWidth = 1280;
	static constexpr std::uint32_t kDefaultHeight = 720;

	std::string programName;

	std::string address = "127.0.0.1";
	std::uint16_t port = kDefaultPort;

	std::uint32_t width = kDefaultWidth;
	std::uint32_t height = kDefaultHeight;

	std::string certificateFile;
	std::string privateKeyFile;

	std::string username;
	std::string password;

	bool pam = false;
	bool virtualDesktop = false;
	bool currentDesktop = false;
	bool currentWayland = false;
	bool audio = false;
	bool control = false;
	bool share = false;
	bool rememberShare = false;
	bool demo = false;
	bool nvenc = false;
	unsigned bitrate = 0;
	std::uint32_t bitmapDepth = 0;
	bool legacyTls = false;
	bool verbose = false;
};

enum class ParseStatus
{
	Ok,
	Help,
	PrepareShare,
	Error
};

/**
 * Parses the command line into \p config.
 *
 * On \p ParseStatus::Error, \p message contains a human readable reason.
 * On \p ParseStatus::Help, \p message contains the usage text.
 */
[[nodiscard]] ParseStatus parseCommandLine(int argc, char** argv, Config& config,
                                           std::string& message);

[[nodiscard]] std::string formatUsage(const Config& config);

} // namespace qilantep
