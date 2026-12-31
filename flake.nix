{
  description = "Fcitx5 voice dictation addon (libfcitx5-dictation + Qt6 capsule helper)";

  inputs = {
    nixpkgs.url = "github:NixOS/nixpkgs/nixos-unstable";
  };

  outputs = { self, nixpkgs }:
    let
      supportedSystems = [ "x86_64-linux" "aarch64-linux" ];
      forAllSystems = nixpkgs.lib.genAttrs supportedSystems;
      mkPkgs = system: import nixpkgs { inherit system; };
      commonNativeBuildInputs = pkgs: with pkgs; [
        cmake
        ninja
        pkg-config
        gettext
        kdePackages.extra-cmake-modules
      ];
      commonBuildInputs = pkgs: with pkgs; [
        fcitx5
        libpulseaudio
        curl
        openssl
        zlib
        libopus
        nlohmann_json
        protozero
        qt6.qtbase
        qt6.qtwayland
        kdePackages.layer-shell-qt
      ];
    in
    {
      packages = forAllSystems (system:
        let
          pkgs = mkPkgs system;
          fcitx5-dictation = pkgs.stdenv.mkDerivation {
            pname = "fcitx5-dictation";
            version = "0.1.0";
            src = pkgs.lib.fileset.toSource {
              root = ./.;
              fileset = pkgs.lib.fileset.unions [
                ./CMakeLists.txt
                ./src
                ./tests
                ./po
              ];
            };

            nativeBuildInputs = commonNativeBuildInputs pkgs ++ [
              pkgs.qt6.wrapQtAppsHook
            ];

            buildInputs = commonBuildInputs pkgs;

            checkInputs = with pkgs; [
              catch2_3
            ];

            # Keep libfcitx5-dictation.so completely untouched by Qt wrappers.
            dontWrapQtApps = true;

            postFixup = ''
              if [ -x "$out/libexec/fcitx5-dictation-capsule" ]; then
                wrapQtApp "$out/libexec/fcitx5-dictation-capsule"
              fi
            '';

            doCheck = true;
            checkPhase = ''
              runHook preCheck
              ctest --output-on-failure
              runHook postCheck
            '';

            meta = with pkgs.lib; {
              description = "A lightweight voice input addon for fcitx5";
              license = licenses.lgpl21Plus;
              platforms = platforms.linux;
            };
          };
        in
        {
          inherit fcitx5-dictation;
          default = fcitx5-dictation;
        });

      overlays.default = final: prev: {
        fcitx5-dictation = self.packages.${prev.stdenv.hostPlatform.system}.fcitx5-dictation;
      };

      devShells = forAllSystems (system:
        let
          pkgs = mkPkgs system;
        in
        {
          default = pkgs.mkShell {
            nativeBuildInputs = commonNativeBuildInputs pkgs ++ [
              pkgs.clang-tools
            ];

            buildInputs = commonBuildInputs pkgs ++ [
              pkgs.catch2_3
            ];
          };
        });
    };
}
