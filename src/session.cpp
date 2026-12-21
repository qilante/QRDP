#include "session.h"
#include <security/pam_appl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/prctl.h>
#include <unistd.h>
#include <pwd.h>
#include <fcntl.h>
#include <poll.h>
#include <memory>
#include <vector>
#include <sys/pidfd.h>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace qilantep
{
namespace
{
struct Request
{
	unsigned width{}, height{};
	char host[256]{};
	char password[513]{};
	~Request()
	{
		explicit_bzero(password, sizeof(password));
	}
};

struct Answers
{
	const char *user;
	const char *password;
	bool prompted = false;
};

int conversation(int count, const pam_message **messages, pam_response **result, void *data)
{
	auto &answers = *static_cast<Answers *>(data);
	if (count <= 0 || count > PAM_MAX_NUM_MSG)
		return PAM_CONV_ERR;
	auto *replies = static_cast<pam_response *>(calloc(count, sizeof(pam_response)));
	if (!replies)
		return PAM_BUF_ERR;
	for (int i = 0; i < count; ++i)
	{
		switch (messages[i]->msg_style)
		{
		case PAM_TEXT_INFO:
		case PAM_ERROR_MSG:
			continue;
		case PAM_PROMPT_ECHO_ON:
			replies[i].resp = strdup(answers.user);
			break;
		case PAM_PROMPT_ECHO_OFF:
			if (answers.prompted || !answers.password)
				goto fail;
			answers.prompted = true;
			replies[i].resp = strdup(answers.password);
			break;
		default:
			goto fail;
		}
		if (!replies[i].resp)
			goto fail;
	}
	*result = replies;
	return PAM_SUCCESS;
fail:
	for (int i = 0; i < count; ++i)
	{
		if (replies[i].resp)
			explicit_bzero(replies[i].resp, strlen(replies[i].resp));
		free(replies[i].resp);
	}
	free(replies);
	return PAM_CONV_ERR;
}

struct Transaction
{
	pam_handle_t *handle{};
	Answers answers{};
	int status = PAM_SYSTEM_ERR;
	bool credentials = false;
	bool opened = false;

	~Transaction()
	{
		if (!handle)
			return;
		if (opened)
			pam_close_session(handle, PAM_SILENT);
		if (credentials)
			pam_setcred(handle, PAM_DELETE_CRED);
		pam_end(handle, status);
	}

	bool check(const char *policy, const char *user, Request &request)
	{
		answers = {user, request.password};
		pam_conv conv{conversation, &answers};
		status = pam_start_confdir("qilanterdp", user, &conv, policy, &handle);
		if (status != PAM_SUCCESS)
			return false;
		for (const char *name : {"XDG_RUNTIME_DIR", "XDG_SESSION_TYPE", "XDG_CURRENT_DESKTOP",
								 "XDG_CONFIG_HOME", "XDG_CACHE_HOME", "DBUS_SESSION_BUS_ADDRESS",
								 "WAYLAND_DISPLAY", "KDE_FULL_SESSION", "KDE_SESSION_VERSION"})
		{
			if (const char *value = getenv(name))
			{
				const std::string entry = std::string(name) + "=" + value;
				pam_putenv(handle, entry.c_str());
			}
		}
		status = pam_set_item(handle, PAM_RHOST, request.host);
		if (status == PAM_SUCCESS)
			status = pam_authenticate(handle, PAM_DISALLOW_NULL_AUTHTOK);
		explicit_bzero(request.password, sizeof(request.password));
		answers.password = nullptr;
		if (status != PAM_SUCCESS || !answers.prompted)
			return false;
		status = pam_acct_mgmt(handle, PAM_SILENT);
		const void *actual = nullptr;
		return status == PAM_SUCCESS && pam_get_item(handle, PAM_USER, &actual) == PAM_SUCCESS && actual &&
			   strcmp(static_cast<const char *>(actual), user) == 0;
	}

	bool open()
	{
		status = pam_setcred(handle, PAM_ESTABLISH_CRED);
		if (status != PAM_SUCCESS)
			return false;
		credentials = true;
		status = pam_open_session(handle, PAM_SILENT);
		opened = status == PAM_SUCCESS;
		return opened;
	}
};

std::string writeSessionLauncher(const std::string &runtime)
{
	const std::string path = runtime + "/session";
	static constexpr char script[] =
		"#!/bin/sh\n"
		"if [ -n \"${PAM_KWALLET5_LOGIN:-}\" ]; then\n"
		"    i=0\n"
		"    while [ \"$i\" -lt 40 ] && [ ! -S \"$PAM_KWALLET5_LOGIN\" ]; do\n"
		"        i=$((i + 1))\n"
		"        sleep 0.05\n"
		"    done\n"
		"    if [ -S \"$PAM_KWALLET5_LOGIN\" ]; then\n"
		"        if [ -x /usr/lib/pam_kwallet_init ]; then\n"
		"            /usr/lib/pam_kwallet_init\n"
		"        elif [ -x /usr/libexec/pam_kwallet_init ]; then\n"
		"            /usr/libexec/pam_kwallet_init\n"
		"        fi\n"
		"        i=0\n"
		"        while [ \"$i\" -lt 40 ]; do\n"
		"            if dbus-send --session --print-reply --dest=org.freedesktop.DBus \\\n"
		"                /org/freedesktop/DBus org.freedesktop.DBus.NameHasOwner \\\n"
		"                string:org.kde.ksecretd 2>/dev/null | grep -q 'boolean true' ||\n"
		"               dbus-send --session --print-reply --dest=org.freedesktop.DBus \\\n"
		"                /org/freedesktop/DBus org.freedesktop.DBus.NameHasOwner \\\n"
		"                string:org.kde.kwalletd6 2>/dev/null | grep -q 'boolean true'; then\n"
		"                break\n"
		"            fi\n"
		"            i=$((i + 1))\n"
		"            sleep 0.05\n"
		"        done\n"
		"    fi\n"
		"fi\n"
		"exec /usr/bin/plasmashell\n";
	const int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0700);
	if (fd < 0)
		return {};
	const char *ptr = script;
	size_t left = sizeof(script) - 1;
	while (left > 0)
	{
		const ssize_t n = write(fd, ptr, left);
		if (n < 0)
		{
			if (errno == EINTR)
				continue;
			close(fd);
			unlink(path.c_str());
			return {};
		}
		ptr += n;
		left -= static_cast<size_t>(n);
	}
	if (close(fd) != 0)
	{
		unlink(path.c_str());
		return {};
	}
	return path;
}

pid_t launch(const Config &config, pam_handle_t *handle, const std::string &runtime)
{
	const auto width = std::to_string(config.width);
	const auto height = std::to_string(config.height);
	std::vector<std::string> pamEnv;
	if (char **list = pam_getenvlist(handle))
	{
		for (char **p = list; *p; ++p)
		{
			pamEnv.emplace_back(*p);
			free(*p);
		}
		free(list);
	}
	const auto sessionCmd = runtime + "/start-plasma";
	const char *kwalletSocket = pam_getenv(handle, "PAM_KWALLET5_LOGIN");
	if (kwalletSocket && *kwalletSocket)
	{
		if (writeSessionLauncher(runtime).empty()) return -1;
	}
	const pid_t parent = getpid();
	const auto pid = fork();
	if (pid == 0)
	{
		signal(SIGINT, SIG_DFL);
		signal(SIGTERM, SIG_DFL);
		if (prctl(PR_SET_PDEATHSIG, SIGTERM) || getppid() != parent)
			_exit(1);
		for (const auto &entry : pamEnv)
		{
			if (const auto eq = entry.find('='); eq != std::string::npos)
				setenv(entry.substr(0, eq).c_str(), entry.c_str() + eq + 1, 1);
		}
		setenv("KWIN_DISABLE_VULKAN", "1", 1);
		execl("/usr/bin/kwin_wayland_wrapper", "kwin_wayland_wrapper", "--virtual", "--xwayland", "--width",
			  width.c_str(), "--height", height.c_str(), "--exit-with-session", sessionCmd.c_str(),
			  nullptr);
		_exit(127);
	}
	return pid;
}

int supervise(int fd, const Config &config, const char *user, const std::string &runtime)
{
	signal(SIGTERM, SIG_IGN);
	signal(SIGINT, SIG_IGN);
	const auto policy = runtime + "/pam.d";
	const auto socket = runtime + "/wayland-qilante";
	std::unique_ptr<Transaction> session;
	pid_t desktop = -1;
	using Clock = std::chrono::steady_clock;
	auto retry = Clock::now();
	while (true)
	{
		if (desktop > 0 && waitpid(desktop, nullptr, WNOHANG) == desktop)
			return SIGUSR1;
		pollfd events{fd, POLLIN, 0};
		int ready = poll(&events, 1, desktop > 0 ? 1000 : -1);
		if (ready == 0 || (ready < 0 && errno == EINTR))
			continue;
		Request request;
		if (ready < 0 || recv(fd, &request, sizeof(request), 0) != sizeof(request))
			break;
		auto login = std::make_unique<Transaction>();
		int result = 0;
		if (Clock::now() >= retry)
		{
			if (!login->check(policy.c_str(), user, request))
			{
				retry = Clock::now() + std::chrono::seconds(2);
			}
			else if (config.currentDesktop)
				result = 1; // Verify only. The existing session belongs to its original login.
			else if (desktop > 0)
				result = desktop;
			else
			{
				session = std::move(login);
				if (!session->open())
				{
					fprintf(stderr, "PAM session failed: %s\n",
							pam_strerror(session->handle, session->status));
					break;
				}
				Config desktopConfig = config;
				desktopConfig.width = request.width;
				desktopConfig.height = request.height;
				desktop = launch(desktopConfig, session->handle, runtime);
				if (desktop < 0)
					break;
				for (int n = 0; n < 200 && access(socket.c_str(), F_OK); ++n)
				{
					if (waitpid(desktop, nullptr, WNOHANG) == desktop)
						return SIGTERM;
					usleep(50000);
				}
				if (access(socket.c_str(), F_OK))
					break;
				result = desktop;
			}
		}
		if (send(fd, &result, sizeof(result), MSG_NOSIGNAL) != sizeof(result))
			break;
	}
	if (desktop > 0)
	{
		kill(desktop, SIGTERM);
		waitpid(desktop, nullptr, 0);
	}
	return 0;
}
} // namespace

bool LoginSession::start(const Config &config, std::string &error)
{
	const char *runtime = getenv(config.currentDesktop ? "QILANTE_SHARE_RUNTIME" : "XDG_RUNTIME_DIR");
	const auto *pw = getpwuid(getuid());
	struct stat info{};
	if (!getuid() || getuid() != geteuid() || !pw || !runtime || (!config.currentDesktop && !getenv("QILANTE_PAM_SESSION")) ||
		stat(runtime, &info) || info.st_uid != getuid() || (info.st_mode & 077) ||
		access((std::string(runtime) + "/pam.d/qilanterdp").c_str(), R_OK))
	{
		error = "Use the corresponding desktop launcher as the intended Linux user";
		return false;
	}
	account = pw->pw_name;
	int pair[2];
	if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, pair))
	{
		error = strerror(errno);
		return false;
	}
	const auto parent = getpid();
	helper = fork();
	if (helper == 0)
	{
		// If Plasma logs out, stop this listener instead of leaving a stale desktop.
		const int listener = pidfd_open(parent, 0);
		if (getppid() != parent)
			_exit(1);
		close(pair[0]);
		const int desktopSignal = supervise(pair[1], config, account.c_str(), runtime);
		if (listener >= 0)
		{
			if (desktopSignal)
				pidfd_send_signal(listener, desktopSignal, nullptr, 0);
			close(listener);
		}
		_exit(0);
	}
	close(pair[1]);
	if (helper < 0)
	{
		close(pair[0]);
		error = "Cannot start PAM helper";
		return false;
	}
	channel = pair[0];
	fprintf(stderr, "PAM login for %s. %s after authentication.\n", account.c_str(),
	        config.currentDesktop ? "Current display shared" : "Plasma starts");
	return true;
}

LoginSession::~LoginSession()
{
	if (channel >= 0)
		close(channel);
	if (helper > 0)
		waitpid(helper, nullptr, 0);
}

int LoginSession::authenticate(const char *user, const char *password, const char *host, unsigned width, unsigned height)
{
	if (!user || account != user || !password || !*password)
		return 0;
	Request request;
	if (strlen(password) >= sizeof(request.password))
		return 0;
	request.width = width;
	request.height = height;
	strcpy(request.password, password);
	snprintf(request.host, sizeof(request.host), "%s", host ? host : "");
	int result = 0;
	if (send(channel, &request, sizeof(request), MSG_NOSIGNAL) != sizeof(request))
		return -1;
	explicit_bzero(request.password, sizeof(request.password));
	if (recv(channel, &result, sizeof(result), 0) != sizeof(result))
		return -1;
	return result;
}
} // namespace qilantep
