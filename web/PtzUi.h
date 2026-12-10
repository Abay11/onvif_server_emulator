#pragma once

#include "../onvif/PtzController.h"

namespace osrv::web
{
class PtzFieldError : public std::invalid_argument
{
public:
	PtzFieldError(std::string field, const char* message) : std::invalid_argument(message), field(std::move(field))
	{
	}
	std::string field;
};

std::string PtzCatalog(const utility::media::MediaProfilesManager& manager, const ptz::Tree& nodes);
std::string PtzStatus(const utility::media::MediaProfilesManager& manager, const ptz::Tree& nodes,
											ptz::Controller& controller, const std::string& channel, const std::string& profile);
std::string PtzCommand(const utility::media::MediaProfilesManager& manager, const ptz::Tree& nodes,
								ptz::Controller& controller, const ptz::Tree& command);
} // namespace osrv::web
