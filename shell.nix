{ pkgs ? import <nixpkgs> { } }:
pkgs.mkShell {
  packages = with pkgs; [ cmake ninja pkg-config sdl3 libjpeg_turbo pipewire clang-tools ];
  # The prebuilt ONNX Runtime and its WebGPU plugin load these at run time.
  LD_LIBRARY_PATH = pkgs.lib.makeLibraryPath [ pkgs.vulkan-loader pkgs.stdenv.cc.cc.lib ]
    + ":/run/opengl-driver/lib";
}
