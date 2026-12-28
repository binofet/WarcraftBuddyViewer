// What the client asks about and no relayed packet has answered: items, kinds of creature and object, and the names of maps.
// None of it is part of this program. It is read, when first needed, from a folder of the user's own:
// $WB_VIEW_DATA, else wb-view-data beside the program, else ~/.local/share/wb-view.
//   items.gz, creatures.gz, objects.gz   gzip; for each entry a 32-bit length and the whole reply packet, which begins with the entry
//   maps.txt                 a line a map: number, tab, name, tab, zone; 0 or nothing where a map has several
// Without them a take goes on, and what is missing is said in the notes.
#pragma once
#include <string>

#include "bytes.h"

ByteView item_template(uint32_t entry);  // Empty if there is none.
ByteView creature_template(uint32_t entry);
ByteView object_template(uint32_t entry);  // A ship's has its route: the client shows none without.
std::string map_name(uint32_t map);  // "Unknown map (N)" if there is none.
uint32_t map_zone(uint32_t map);     // 0 if it is not one zone, or not known.
