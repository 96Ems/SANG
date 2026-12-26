#pragma once

// .inc sources are also dependencies of Blood's native object cache.
static const char ui_shaders_wgsl[] = {
#embed "shaders.wgsl.inc" suffix(,)
    0
};

static const char ui_backdrop_wgsl[] = {
#embed "backdrop.wgsl.inc" suffix(,)
    0
};
