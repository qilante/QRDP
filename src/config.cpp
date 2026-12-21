#include "config.h"
#include <cstdlib>

#include <fstream>
#include <sstream>
#include <string>
#include <string_view>

namespace qilantep
{
namespace
{

constexpr std::string_view kProgramDefault = "qilanterdp";

bool parseUnsigned(const std::string_view text, std::uint64_t& out, const std::uint64_t max)
{
	if (text.empty())
		return false;

	std::uint64_t value = 0;
	for (const char c : text)
	{
		if (c < '0' || c > '9')
			return false;

		value = value * 10 + static_cast<std::uint64_t>(c - '0');
		if (value > max)
			return false;
	}

	out = value;
	return true;
}

bool readFileTrimmed(const std::string& path, std::string& out, std::string& error)
{
	std::ifstream stream(path, std::ios::binary);
	if (!stream)
	{
		error = "cannot read '" + path + "'";
		return false;
	}

	std::ostringstream buffer;
	buffer << stream.rdbuf();
	out = buffer.str();

	while (!out.empty() && (out.back() == '\n' || out.back() == '\r'))
		out.pop_back();

	return true;
}

} // namespace

std::string formatUsage(const Config& config)
{
	std::ostringstream out;
	const std::string program = config.programName.empty() ? std::string(kProgramDefault)
	                                                       : config.programName;

	out << "Usage: " << program << " [options]\n"
	    << "\n"
	    << "QilanteRDP authenticated TLS RDP server.\n"
	    << "\n"
	    << "Options:\n"
	    << "  -a, --address <addr>     Bind address (default: " << config.address << ")\n"
	    << "  -p, --port <port>        Bind port, 1-65535 (default: " << config.port
	    << ")\n"
	    << "  -w, --width <px>         Desktop width (default: " << config.width << ")\n"
	    << "  -h, --height <px>        Desktop height (default: " << config.height << ")\n"
	    << "      --cert <file>        PEM certificate (required)\n"
	    << "      --key <file>         PEM private key (required)\n"
	    << "  -u, --username <user>    RDP username for file/password mode\n"
	    << "      --pam                Authenticate the launcher account via Linux PAM\n"
	    << "      --password <pass>    RDP password (unless using --pam)\n"
	    << "      --password-file <f>  Read password from file (first line)\n"
	    << "      --share              Share a monitor via the desktop portal\n"
	    << "      --prepare-share      Request a local Wayland grant and exit without listening\n"
	    << "      --remember-share     Request persistent Wayland sharing approval\n"
		<< "      --audio              Allow audio on the selected desktop\n"
	    << "      --control            Allow input on the selected desktop\n"
	    << "      --current-desktop    Share the current Wayland or X11 desktop (use launcher)\n"
	    << "      --virtual-desktop    Capture the private display (use launcher)\n"
	    << "      --nvenc              Try NVIDIA H.264 over RDPGFX (up to 60 FPS)\n"
	    << "      --bitrate <kbit/s>   NVENC target bitrate (default: automatic)\n"
	    << "      --demo               Stream a moving test pattern\n"
	    << "      --bitmap             Send bitmap updates up to 24 bits\n"
	    << "      --bitmap16           Force 16-bit RGB565 bitmap updates\n"
	    << "      --legacy-tls         Permit deprecated TLS 1.0/1.1 (insecure)\n"
	    << "  -v, --verbose            Verbose logging\n"
	    << "      --help               Show this help\n";
	return out.str();
}

ParseStatus parseCommandLine(int argc, char** argv, Config& config, std::string& message)
{
	config.programName = (argc > 0 && argv[0] != nullptr) ? argv[0] : kProgramDefault;

	auto fail = [&message](const std::string& text) {
		message = text;
		return ParseStatus::Error;
	};

	bool prepareShare = false;
	for (int i = 1; i < argc; ++i)
	{
		const std::string_view arg = argv[i];

		if (arg == "--help" || arg == "-?")
		{
			message = formatUsage(config);
			return ParseStatus::Help;
		}
		else if (arg == "--address" || arg == "-a")
		{
			if (++i >= argc)
				return fail("missing value for --address");
			config.address = argv[i];
		}
		else if (arg == "--port" || arg == "-p")
		{
			if (++i >= argc)
				return fail("missing value for --port");
			std::uint64_t value = 0;
			if (!parseUnsigned(argv[i], value, 65535) || value == 0)
				return fail("invalid --port value");
			config.port = static_cast<std::uint16_t>(value);
		}
		else if (arg == "--width" || arg == "-w")
		{
			if (++i >= argc)
				return fail("missing value for --width");
			std::uint64_t value = 0;
			if (!parseUnsigned(argv[i], value, 8192) || value == 0)
				return fail("invalid --width value");
			config.width = static_cast<std::uint32_t>(value);
		}
		else if (arg == "--height" || arg == "-h")
		{
			if (++i >= argc)
				return fail("missing value for --height");
			std::uint64_t value = 0;
			if (!parseUnsigned(argv[i], value, 8192) || value == 0)
				return fail("invalid --height value");
			config.height = static_cast<std::uint32_t>(value);
		}
		else if (arg == "--cert")
		{
			if (++i >= argc)
				return fail("missing value for --cert");
			config.certificateFile = argv[i];
		}
		else if (arg == "--key")
		{
			if (++i >= argc)
				return fail("missing value for --key");
			config.privateKeyFile = argv[i];
		}
		else if (arg == "--pam")
			config.pam = true;
		else if (arg == "--username" || arg == "-u")
		{
			if (++i >= argc)
				return fail("missing value for --username");
			config.username = argv[i];
		}
		else if (arg == "--password")
		{
			if (++i >= argc)
				return fail("missing value for --password");
			config.password = argv[i];
		}
		else if (arg == "--password-file")
		{
			if (++i >= argc)
				return fail("missing value for --password-file");
			std::string error;
			if (!readFileTrimmed(argv[i], config.password, error))
				return fail(error + "; check that the file exists and is readable");
		}
		else if (arg == "--share")
		{
			config.share = true;
		}
		else if (arg == "--prepare-share")
			prepareShare = true;
		else if (arg == "--remember-share")
		{
			config.rememberShare = true;
		}
		else if (arg == "--audio")
			config.audio = true;
		else if (arg == "--control")
			config.control = true;
		else if (arg == "--current-desktop")
			config.currentDesktop = true;
		else if (arg == "--virtual-desktop")
		{
			config.virtualDesktop = true;
		}
		else if (arg == "--nvenc")
			config.nvenc = true;
		else if (arg == "--bitrate")
		{
			std::uint64_t rate = 0;
			if (++i >= argc || !parseUnsigned(argv[i], rate, 200000) || rate < 1000)
				return fail("--bitrate must be 1000 to 200000 kbit/s");
			config.bitrate = static_cast<unsigned>(rate);
		}
		else if (arg == "--demo")
		{
			config.demo = true;
		}
		else if (arg == "--bitmap" || arg == "--bitmap16")
		{
			config.bitmapDepth = arg == "--bitmap16" ? 16 : 24;
		}
		else if (arg == "--legacy-tls")
		{
			config.legacyTls = true;
		}
		else if (arg == "--verbose" || arg == "-v")
		{
			config.verbose = true;
		}
		else
		{
			return fail("unknown option '" + std::string(arg) + "'");
		}
	}

	if (prepareShare)
	{
		const auto* type = std::getenv("XDG_SESSION_TYPE");
		if (!type || std::string_view(type) != "wayland" || config.virtualDesktop || config.demo)
			return fail("--prepare-share must run locally in the Wayland desktop you want to share");
		return ParseStatus::PrepareShare;
	}
	if (config.bitrate && !config.nvenc) return fail("--bitrate requires --nvenc");
	if (config.nvenc && config.bitmapDepth) return fail("--nvenc and bitmap modes are mutually exclusive");
	if (config.currentDesktop)
	{
		const auto* type = std::getenv("XDG_SESSION_TYPE");
		config.currentWayland = type && std::string_view(type) == "wayland";
	}
	if (config.currentDesktop && (!config.pam || config.virtualDesktop || config.share || config.demo))
		return fail("--current-desktop requires --pam and cannot be combined with other capture modes");
	if (config.audio && !config.virtualDesktop && !config.currentDesktop)
		return fail("--audio requires --current-desktop or --virtual-desktop");

	if (config.control && !config.virtualDesktop && !config.currentDesktop)
		return fail("--control requires --current-desktop or --virtual-desktop");
	if (config.virtualDesktop && (config.share || config.demo))
		return fail("--virtual-desktop cannot be combined with --share or --demo");
	if (config.rememberShare && !config.share && !config.currentWayland)
		return fail("--remember-share requires --share or a current Wayland desktop");
	if (config.share && config.demo) return fail("choose either --share or --demo");
	if (config.address.empty())
		return fail("--address must not be empty");

	if (config.certificateFile.empty())
		return fail("--cert is required (TLS is mandatory)");

	if (config.privateKeyFile.empty())
		return fail("--key is required (TLS is mandatory)");

	if (config.pam)
	{
#ifndef QILANTE_PAM
		return fail("PAM mode requires the host build with Linux PAM and Plasma support");
#endif
		if ((!config.virtualDesktop && !config.currentDesktop) || config.legacyTls)
			return fail("--pam requires a desktop launcher and TLS 1.2 or newer");
		if (!config.username.empty() || !config.password.empty())
			return fail("--pam uses the current Linux account; omit --username and --password options");
	}
	else if (config.username.empty())
		return fail("--username is required; QilanteRDP never accepts anonymous sessions");

	if (!config.pam && config.password.empty())
		return fail("a password is required (--password or --password-file)");

	if (config.width < 64 || config.height < 64)
		return fail("--width and --height must be at least 64");

	return ParseStatus::Ok;
}

} // namespace qilantep
