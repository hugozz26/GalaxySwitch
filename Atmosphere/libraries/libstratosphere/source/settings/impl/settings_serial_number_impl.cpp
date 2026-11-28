/*
 * Copyright (c) Atmosphère-NX
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms and conditions of the GNU General Public License,
 * version 2, as published by the Free Software Foundation.
 *
 * This program is distributed in the hope it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License for
 * more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */
#include <stratosphere.hpp>
#include "settings_serial_number_impl.hpp"

#include <cstring>

namespace ams::settings::impl {

    Result GetSerialNumber(settings::factory::SerialNumber *out) {
        #if defined(ATMOSPHERE_OS_HORIZON) && defined(ATMOSPHERE_BOARD_NINTENDO_NX)
        static_assert(sizeof(*out) == sizeof(::SetCalSerialNumber));
        R_RETURN(::setcalGetSerialNumber(reinterpret_cast<::SetCalSerialNumber *>(out)));
        #else
        std::memset(out, 0, sizeof(*out));
        R_SUCCEED();
        #endif
    }

    Result GetSerialNumber(settings::system::SerialNumber *out) {
        #if defined(ATMOSPHERE_OS_HORIZON) && defined(ATMOSPHERE_BOARD_NINTENDO_NX)
        static_assert(sizeof(*out) == sizeof(::SetSysSerialNumber));
        R_RETURN(::setsysGetSerialNumber(reinterpret_cast<::SetSysSerialNumber *>(out)));
        #else
        std::memset(out, 0, sizeof(*out));
        R_SUCCEED();
        #endif
    }

}
