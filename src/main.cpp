#include <csignal>
#include <cstdlib>
#include <iostream>
#include <string>

#include "config.h"
#include "diagnostics.h"
#include "server.h"
#include "capture.h"
#include <X11/Xlib.h>

int main(int argc, char** argv)
{
    signal(SIGPIPE, SIG_IGN);
	XInitThreads();
	qilantep::Config config;
	std::string message;

	const qilantep::ParseStatus status =
	    qilantep::parseCommandLine(argc, argv, config, message);

	if (status == qilantep::ParseStatus::Help)
	{
		std::cout << message;
		return EXIT_SUCCESS;
	}

	if (status == qilantep::ParseStatus::Error)
	{
		std::cerr << message << "\n\n" << qilantep::formatUsage(config) << std::endl;
		return EXIT_FAILURE;
	}

	if (status == qilantep::ParseStatus::PrepareShare)
	{
		try
		{
			qilantep::Capture local;
			local.prepareShare(config.control);
			return EXIT_SUCCESS;
		}
		catch (const std::exception& e)
		{
			std::cerr << "Cannot prepare desktop sharing: " << e.what() << '\n';
			return EXIT_FAILURE;
		}
	}

	if (!qilantep::diag::init(config.verbose))
	{
		std::cerr << "qilanterdp: diagnostics initialization failed" << std::endl;
		return EXIT_FAILURE;
	}
	qilantep::diag::log("server startup requested");

	qilantep::RdpServer server(config);

	std::string error;
	if (!server.start(error))
	{
		qilantep::diag::log("server startup failed");
		std::cerr << "qilanterdp: " << error << std::endl;
		return EXIT_FAILURE;
	}

	qilantep::diag::log("server entering run loop");
	return server.run();
}
