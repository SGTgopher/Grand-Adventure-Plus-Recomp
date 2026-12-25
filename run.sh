# Run the built game. Without settings: no window, stops after BOOT_SECONDS (tests: GX_FRAMES, PAD_SCRIPT).
# With PLAY=1: opens the window (SCALE, SHOW_FPS, WINDOW, see gpu.c) and draws on the graphics card.
cd "$(dirname "$0")" && mkdir -p frames || exit 1
export GALLIUM_DRIVER=${GALLIUM_DRIVER:-d3d12} MESA_D3D12_DEFAULT_ADAPTER_NAME=${MESA_D3D12_DEFAULT_ADAPTER_NAME:-NVIDIA}
[ -n "$AUDIO" ] && exec 3>&2 2>&1       # sound leaves on stderr, ordinary messages join stdout
BOOT=~/ga_lift/boot DOL=../ga_decomp/orig/GOQE/main.dol             # the developer build (build.py)
[ -n "$BUILD" ] && BOOT=~/ga_lift/$BUILD/boot DOL=builds/$BUILD/dol/$CODE.dol      # a disc set up by gamesetup.py
exec stdbuf -oL $BOOT $DOL "${1:-../../../Archive/stock_isos/(GC) One Piece - Grand Adventure.iso}"
