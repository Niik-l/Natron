/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
 * (C) 2013-2018 INRIA and Alexandre Gauthier-Foichat
 *
 * Natron is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * Natron is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with Natron.  If not, see <http://www.gnu.org/licenses/gpl-2.0.html>
 * ***** END LICENSE BLOCK ***** */

#ifndef NATRON_GLOBAL_MACBUNDLEPATHS_H
#define NATRON_GLOBAL_MACBUNDLEPATHS_H

/* Derive the runtime paths from the .app layout so a bundled Natron needs no
 * environment variables. Only active on macOS, and only when the executable
 * really lives inside "*.app/Contents/MacOS" (a dev build keeps using whatever
 * the shell exported). tools/macos-bundle.py builds that layout.
 */

#if defined(__APPLE__)

#include <mach-o/dyld.h>

#include <cstdlib>
#include <cstring>
#include <string>

#include <limits.h>
#include <sys/stat.h>

namespace Natron {

inline bool
macBundlePathExists(const std::string& path)
{
    struct stat st;
    return ::stat(path.c_str(), &st) == 0;
}

inline void
setupMacBundleEnvironment()
{
    char exePath[PATH_MAX] = {0};
    uint32_t size = sizeof(exePath);

    if (_NSGetExecutablePath(exePath, &size) != 0) {
        return;
    }
    const std::string exe(exePath);
    const std::string::size_type slash = exe.find_last_of('/');
    if (slash == std::string::npos) {
        return;
    }
    const std::string macosDir  = exe.substr(0, slash);   // .../Contents/MacOS
    const std::string contents  = macosDir + "/..";       // .../Contents
    const std::string resources = contents + "/Resources";

    if ( !macBundlePathExists(resources) ) {
        return; // not a bundle: leave the environment alone
    }

    const auto setIfUnset = [](const char* name, const std::string& value) {
        if ( ::getenv(name) == nullptr ) {
            ::setenv(name, value.c_str(), 1);
        }
    };

    setIfUnset("NATRON_RESOURCES_PATH", resources);
    setIfUnset("NATRON_PLUGIN_PATH",    contents + "/PlugIns");
    setIfUnset("OFX_PLUGIN_PATH",       contents + "/PlugIns/OFX");

    const std::string ocio = resources + "/OpenColorIO-Configs/natron/config.ocio";
    if ( macBundlePathExists(ocio) ) {
        setIfUnset("OCIO", ocio);
    }
    const std::string fonts = resources + "/etc/fonts";
    if ( macBundlePathExists(fonts) ) {
        setIfUnset("FONTCONFIG_PATH", fonts);
    }
    const std::string pyhome = contents + "/Frameworks/python";
    if ( macBundlePathExists(pyhome) ) {
        setIfUnset("PYTHONHOME", pyhome);
    }
}

} // namespace Natron

#endif // __APPLE__
#endif // NATRON_GLOBAL_MACBUNDLEPATHS_H
