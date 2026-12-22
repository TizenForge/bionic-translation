{
  description = "The tests of bionic-translation as an app for Samsung Tizen TVs";

  inputs = {
    # Its package set builds for the TV with glibc 2.24.
    android-translation-layer.url = "git+https://github.com/TizenForge/android-translation-layer.git?ref=tizen";
  };

  outputs =
    {
      self,
      android-translation-layer,
    }:
    let
      inherit (android-translation-layer.inputs) nixpkgs loader platform;
      system = "x86_64-linux";
      pkgs = nixpkgs.legacyPackages.${system};
      inherit (pkgs) lib;
      inherit (android-translation-layer.lib.nix) tv;
      cts =
        pkgs.runCommand "cts-bionic-android-12"
          {
            nativeBuildInputs = [ pkgs.python3 ];
            outputHashMode = "recursive";
            outputHash = "sha256-X6HZThzw8Ebxln5Aw4SY0A8GOIZ4m+7Jx90tMcLcnzI=";
          }
          "NIX_SSL_CERT_FILE=${pkgs.cacert}/etc/ssl/certs/ca-bundle.crt python3 ${../fetch_cts.py} $out arm";
      source = lib.fileset.toSource {
        root = ../..;
        fileset = lib.fileset.unions [
          ../../meson.build
          ../../cfg.d
          ../../libc
          ../../libm
          ../../libstdc++_standalone
          ../../linker
          ../../main_executable
          ../../pthread_wrapper
          ../../shared
          ../../wrapper
          (lib.fileset.fileFilter (file: file.hasExt "c" || file.hasExt "h" || file.name == "meson.build" || file.name == "property_info.py") ../.)
        ];
      };

      bionic = tv.bionic-translation.overrideAttrs (old: {
        src = source;
        nativeBuildInputs = old.nativeBuildInputs ++ [ pkgs.lld ];
        postBuild = (old.postBuild or "") + "ninja tv_tests\n";
        postInstall = (old.postInstall or "") + ''
          mkdir -p $out/tests/fixtures
          cp tests/tv/*.so tests/libnativehelper.so tests/run-as $out/tests/
          cp tests/fixtures/*.so $out/tests/fixtures/
        '';
      });

      # The package has all libraries that the TV does not have.
      files = pkgs.runCommand "bionic-tests-files" { } ''
        mkdir -p $out/cts $out/fixtures
        cp -L ${bionic}/lib/lib{dl,c,pthread,stdc++}_bio.so.0 $out/
        cp -L ${bionic}/tests/libsuite_*.so $out/
        cp -L ${bionic}/tests/fixtures/*.so $out/fixtures/
        cp -L ${bionic}/tests/run-as $out/
        chmod u+w $out/run-as
        ${pkgs.patchelf}/bin/patchelf --set-rpath '$ORIGIN' $out/run-as
        cp -L ${tv.binutils-unwrapped}/bin/readelf $out/
        chmod u+w $out/readelf
        ${pkgs.patchelf}/bin/patchelf --set-rpath '$ORIGIN' $out/readelf
        cp -r ${bionic}/share $out/share
        cp -r ${cts}/arm/. $out/cts/
        cp -L ${bionic}/tests/libnativehelper.so $out/cts/
        ${lib.concatMapStrings (library: "cp -L ${library} $out/\n") [
          "${tv.libbsd}/lib/libbsd.so.0"
          "${tv.binutils-unwrapped.lib}/lib/libctf-nobfd.so.0"
          "${tv.binutils-unwrapped.lib}/lib/libsframe.so.3"
          "${tv.zlib}/lib/libz.so.1"
          "${tv.libmd}/lib/libmd.so.0"
          "${tv.libelf}/lib/libelf.so.0"
          "${tv.libunwind}/lib/libunwind.so.8"
          "${tv.xz.out}/lib/liblzma.so.5"
          "${tv.stdenv.cc.cc.lib}/${tv.stdenv.hostPlatform.config}/lib/libstdc++.so.6"
          "${tv.stdenv.cc.cc.lib}/${tv.stdenv.hostPlatform.config}/lib/libgcc_s.so.1"
        ]}
        cp ${../cts_skips.txt} $out/cts_skips.txt
        ${pkgs.python3}/bin/python3 ${../property_info.py} $out/properties
        cp ${./suites} $out/suites
      '';

      package = loader.lib.nativeApp rec {
        crate = ./app;
        inherit platform;
        id = "bionic-tests";
        name = "Bionic tests";
        packageId = "io.github.tizenforge.bionic-tests";
        icon = ./app/icon.png;
        privileges = [ "appmanager.launch" ];
        extraApps = [
          {
            appId = "${packageId}.runner";
            name = "Bionic test runner";
            library = "${bionic}/tests/libbionic_runner.so";
            service = true;
            nodisplay = true;
          }
          {
            appId = "${packageId}.root";
            name = "Bionic test runner with root";
            library = "${bionic}/tests/libbionic_runner.so";
            service = true;
            nodisplay = true;
            context = "root";
          }
        ];
        extraFiles = [
          {
            source = files;
            target = "res/app";
          }
        ];
      };
    in
    {
      packages.${system} = {
        default = package;
        inherit bionic files;
        inherit (package) debug;
      };
      checks.${system} = package.checks;
      apps.${system} = package.apps;
      devShells.${system}.default = loader.devShells.${system}.default;
    };
}
