{
  lib,
  stdenv,
  meson,
  ninja,
  pkg-config,
  libxcb,
  xcb-util-cursor,
  cairo,
  libpng,
}:

stdenv.mkDerivation {
  pname = "getshot";
  version = "1.0.0";

  src = lib.fileset.toSource {
    root = ../.;
    fileset = lib.fileset.unions [
      ../meson.build
      ../src
      ../tools
      ../data
    ];
  };

  nativeBuildInputs = [
    meson
    ninja
    pkg-config
  ];

  buildInputs = [
    libxcb
    xcb-util-cursor
    cairo
    libpng
  ];

  meta = {
    description = "Screenshot tool for X11 that stays out of the way";
    license = lib.licenses.gpl3Plus;
    platforms = lib.platforms.linux;
    mainProgram = "getshot";
  };
}
