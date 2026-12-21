#pragma once

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <atomic>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <fcntl.h>
#include <time.h>
#include <unistd.h>

namespace qilantep::diag
{
	inline int g_fd = -1;
	inline bool g_verbose = false;
	inline constexpr size_t g_maxBytes = 8ull * 1024 * 1024;
	inline std::atomic_flag g_warned = ATOMIC_FLAG_INIT;

	inline void warnOnce(const char* msg)
	{
		if (!g_warned.test_and_set(std::memory_order_relaxed))
		{
			const size_t n = std::strlen(msg);
			ssize_t r = ::write(STDERR_FILENO, msg, n);
			(void)r;
		}
	}

	inline bool init(bool verbose)
	{
		g_verbose = verbose;

		const char* path = std::getenv("QILANTE_LOG_FILE");
		if (!path || path[0] == '\0')
			return true;

		if (path[0] != '/')
		{
			warnOnce("diag: QILANTE_LOG_FILE must be an absolute path; file logging disabled\n");
			return false;
		}

		const int fd = ::open(path,
			O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK,
			0600);

		if (fd < 0)
		{
			warnOnce("diag: log file unavailable; file logging disabled\n");
			return false;
		}

		struct stat st {};
		if (::fstat(fd, &st) != 0)
		{
			warnOnce("diag: log fstat failed; file logging disabled\n");
			::close(fd);
			return false;
		}

		if (!S_ISREG(st.st_mode))
		{
			warnOnce("diag: log file is not a regular file; file logging disabled\n");
			::close(fd);
			return false;
		}

		if (st.st_uid != ::geteuid())
		{
			warnOnce("diag: log file is not owned by this user; file logging disabled\n");
			::close(fd);
			return false;
		}

		if (st.st_nlink != 1)
		{
			warnOnce("diag: log file has multiple links; file logging disabled\n");
			::close(fd);
			return false;
		}

		if ((st.st_mode & 07777) != static_cast<mode_t>(0600))
		{
			warnOnce("diag: log file mode is not 0600; file logging disabled\n");
			::close(fd);
			return false;
		}

		g_fd = fd;
		return true;
	}

	inline void log(const char* fmt, ...) __attribute__((format(printf, 1, 2)));

	inline void log(const char* fmt, ...)
	{
		if (!g_verbose && g_fd < 0)
			return;

		char buf[2048];
		struct timespec ts {};
		::clock_gettime(CLOCK_REALTIME, &ts);
		struct tm tmv {};
		::gmtime_r(&ts.tv_sec, &tmv);
		const int hn = ::snprintf(buf, sizeof buf,
			"%04d-%02d-%02dT%02d:%02d:%02d.%03ldZ pid=%d tid=%ld ",
			tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday,
			tmv.tm_hour, tmv.tm_min, tmv.tm_sec, ts.tv_nsec / 1000000,
			static_cast<int>(::getpid()), static_cast<long>(::syscall(SYS_gettid)));
		if (hn <= 0)
			return;

		va_list ap;
		va_start(ap, fmt);
		const int n = ::vsnprintf(buf + hn, sizeof buf - hn - 1, fmt, ap);
		va_end(ap);
		if (n < 0)
			return;

		size_t total = static_cast<size_t>(hn) + static_cast<size_t>(n);
		if (total >= sizeof buf - 1)
			total = sizeof buf - 2;
		if (buf[total - 1] != '\n')
			buf[total++] = '\n';
		buf[total] = '\0';

		if (g_verbose)
		{
			::fwrite(buf, 1, total, stderr);
			::fflush(stderr);
		}

		if (g_fd < 0)
			return;

		struct stat st {};
		if (::fstat(g_fd, &st) != 0)
		{
			warnOnce("diag: log fstat failed; file logging disabled\n");
			return;
		}
		if (static_cast<size_t>(st.st_size) + total > g_maxBytes)
		{
			warnOnce("diag: log file 8MiB limit reached; file writes stopped\n");
			return;
		}

		const ssize_t r = ::write(g_fd, buf, total);
		if (r < 0)
			warnOnce("diag: log write failed; file logging continues best effort\n");
	}
} // namespace qilantep::diag
