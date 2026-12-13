{
  description = "weave: actors, streams, pub/sub, request/response, state machines and serdes on C++20 coroutines";

  # A tarball input (not github:) so the lock pins an immutable release URL.
  inputs.nixpkgs.url = "https://channels.nixos.org/nixos-25.11/nixexprs.tar.xz";

  outputs = { self, nixpkgs }:
    let
      systems = [ "x86_64-linux" "aarch64-linux" ];
      forAll = f: nixpkgs.lib.genAttrs systems (system: f nixpkgs.legacyPackages.${system});
      weaveFor = pkgs: stdenv: stdenv.mkDerivation {
        pname = "weave";
        version = "0.1.0";
        src = nixpkgs.lib.cleanSource ./.;
        nativeBuildInputs = with pkgs; [ meson ninja pkg-config ];
        buildInputs = with pkgs; [ boost catch2_3 ];
        mesonBuildType = "release";
        doCheck = true;
      };
    in {
      packages = forAll (pkgs: {
        default = weaveFor pkgs pkgs.stdenv;
        clang = weaveFor pkgs pkgs.llvmPackages_19.stdenv;
      });

      checks = forAll (pkgs: {
        gcc = weaveFor pkgs pkgs.stdenv;
        clang = weaveFor pkgs pkgs.llvmPackages_19.stdenv;
      });

      devShells = forAll (pkgs: {
        default = pkgs.mkShell {
          # Debug builds use -O0, which glibc's _FORTIFY_SOURCE warns about.
          hardeningDisable = [ "fortify" ];
          # clang-tools first: its clang-tidy and clang-format are wrapped to
          # find the toolchain's headers, unlike the copies in the clang package.
          packages = with pkgs; [
            llvmPackages_19.clang-tools
            meson ninja just pkg-config
            boost catch2_3
            gcc14 llvmPackages_19.clang llvmPackages_19.libllvm
            gcovr cppcheck
          ];
        };
      });

      formatter = forAll (pkgs: pkgs.nixfmt-rfc-style);
    };
}
