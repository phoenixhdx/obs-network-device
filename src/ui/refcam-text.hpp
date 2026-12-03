#pragma once

#include <obs-module.h>

#include <QString>

namespace netdev {

// Localized UI text (data/locale/*.ini, keys "RefCam.*").
inline QString L(const char *key)
{
    return QString::fromUtf8(obs_module_text(key));
}

} // namespace netdev
