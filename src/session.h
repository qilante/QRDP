#pragma once
#include "config.h"
#include <sys/types.h>

namespace qilantep
{
// One local socket pair per listener. Only the single-threaded helper calls PAM.
class LoginSession
{
  public:
	~LoginSession();
	bool start(const Config &config, std::string &error);
	int authenticate(const char *user, const char *password, const char *host, unsigned width, unsigned height);

  private:
	std::string account;
	int channel = -1;
	pid_t helper = -1;
};
} // namespace qilantep
