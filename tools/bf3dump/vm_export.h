#pragma once

#include "bf3/core/install_reader.h"
#include "bf3/render/viewmodel_set.h"

#include <string>

namespace bf3dump {

bool export_viewmodel(const bf3::core::InstallReader &p_reader, const bf3::render::ViewmodelSet &p_set, const std::string &p_dir);

}
