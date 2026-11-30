/* Copyright 2026 Alex Richter
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

#include "quantum.h"
#include "bootloader.h"

/* VIA declares the id_bootloader_jump (0x0B) command but this version of QMK
 * does not implement it, so the board can only be put into its bootloader with
 * the bootmagic button. Handle it here so the RP2040 bootloader can be entered
 * over USB, which lets flashing be scripted. */
bool via_command_kb(uint8_t *data, uint8_t length) {
    if (length > 0 && data[0] == 0x0B /* id_bootloader_jump */) {
        bootloader_jump();
    }
    return false;
}
