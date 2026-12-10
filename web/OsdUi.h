#pragma once

#include <boost/property_tree/ptree_fwd.hpp>
#include <optional>
#include <string>
#include <string_view>

namespace osrv::osd
{
class Catalog;
}
namespace utility::media
{
class MediaProfilesManager;
}
namespace osrv::web
{
std::string ReadOsd(const utility::media::MediaProfilesManager& manager, const osd::Catalog& catalog,
										std::optional<std::string_view> source);
std::string ChangeOsd(const utility::media::MediaProfilesManager& manager, osd::Catalog& catalog,
											const boost::property_tree::ptree& command);
} // namespace osrv::web
