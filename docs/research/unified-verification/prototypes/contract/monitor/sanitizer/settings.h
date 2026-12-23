#pragma once

#if defined(__clang__)
#define SAN_FUNC [[clang::minsize]]
#else
#define SAN_FUNC [[gnu::optimize("Os")]]
#endif
