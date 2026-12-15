// Gets the walk clips out of the player's own installed game, off the game thread (tpbodyclips).
#pragma once
#include <string>
#include "TpBodyClipGraph.hpp"

namespace halo::tpbody {

// The whole read, on the calling thread: finds the animation graph in the containers under paks_dir, unpacks it with
// the decompressor inside game_module, and builds the clips. Writes nothing and changes nothing. Seconds at worst:
// never on the game thread. False = refused, *why says what.
bool clips_from_install(const std::wstring& paks_dir, void* game_module, const ClipWant* want, int n_want, ClipSet* cs, std::string* why);

// The same once per session on a worker thread. start: the first call starts it, the rest return at once. take: 0 = not
// ready yet, 1 = *cs holds the clips (once), -1 = refused, *note says why. *note also carries the load's time.
void clips_load_start();
int  clips_load_take(ClipSet* cs, std::string* note);

}  // namespace halo::tpbody
