// SPDX-License-Identifier: GPL-3.0-or-later
// NoBitsLeft GUI - one window is enough
// Copyright (c) 2026 Markus Debus
#pragma once
#include <functional>

namespace gui {

// true: there is a NoBitsLeft window already, and it has been asked to come to the front
bool wake_other();
// From now on we are the one. false: somebody else was faster (and has been asked, as above).
// wake is called in a thread of its own
bool claim_single(std::function<void()> wake);
void release_single();

} // namespace gui
