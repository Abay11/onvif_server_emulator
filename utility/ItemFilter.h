#pragma once

#include "../onvif/Notification.h"

#include <functional>
#include <string_view>

namespace osrv::event
{
inline constexpr char ItemFilterDialect[] = "http://www.onvif.org/ver10/tev/messageContentFilter/ItemFilter";
using ContentPredicate = std::function<bool(const NotificationMessage&)>;

ContentPredicate ParseItemFilter(std::string_view expression, const std::map<std::string, std::string>& namespaces);
}
