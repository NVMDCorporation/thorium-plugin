#pragma once
#include <memory>
#include "backend.h"
namespace photo {
std::shared_ptr<Backend> findGraphicsCard();    // null when there is none
}
