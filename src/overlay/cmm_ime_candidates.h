#pragma once

#include "cmm_tsf_ime.h"
#include <msctf.h>

namespace cmm::ime {
// 在窗口线程读取原生候选页，并在输入法支持索引选择时有界预读后续候选。
// Read the native page on the window thread and prefetch a bounded continuation when the IME supports indexed selection.
bool ExtractCandidateSnapshot(ITfCandidateListUIElement* element, ImeCandidateSnapshot& snapshot, bool expand);
}
