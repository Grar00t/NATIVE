// Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../desktop/LICENSE.
//
// The Viewer: pictures, HTML and text documents, and ZIP, DOCX and XLSX
// archives. It only reads.
#pragma once
#include "view.hpp"

namespace ui {

App &viewer_app();
// Reads the file and shows it; what is wrong with it shows in the window.
void viewer_open(const char *path);

} // namespace ui
