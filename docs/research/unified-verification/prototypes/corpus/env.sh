# Source this before running anything from the pinned TT-Metal build.
#   simenv wh|bh plain|trace   select a simulator
#   cardenv                    select the Blackhole card (callers must hold the device lock)
E=/home/user/ttkl-env
unset LD_LIBRARY_PATH PYTHONPATH TT_METAL_SIMULATOR ARCH_NAME
export TT_METAL_HOME=$E/tt-metal TT_METAL_RUNTIME_ROOT=$E/tt-metal
export CCACHE_DISABLE=1

simenv() {
    export TT_METAL_SIMULATOR=$E/simbuild/$2/src/_out/$1/libttsim.so
    export TT_METAL_SLOW_DISPATCH_MODE=1 TT_METAL_DISABLE_SFPLOADMACRO=1
}

cardenv() {
    unset TT_METAL_SIMULATOR TT_METAL_SLOW_DISPATCH_MODE TT_METAL_DISABLE_SFPLOADMACRO
}
