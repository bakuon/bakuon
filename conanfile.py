from conan import ConanFile
from conan.tools.cmake import CMakeDeps, CMakeToolchain, cmake_layout


class BakuonConan(ConanFile):
    name = "bakuon"
    version = "0.1.0"
    package_type = "application"
    settings = "os", "arch", "compiler", "build_type"
    exports_sources = (
        "CMakeLists.txt",
        "cmake/*",
        "include/*",
        "src/*",
        "apps/*",
        "tests/*",
        "protocols/*",
    )
    options = {"with_tests": [True, False]}
    default_options = {"with_tests": True}

    def requirements(self):
        self.requires("boost/1.86.0")
        self.requires("protobuf/5.27.0")
        self.requires("spdlog/1.15.0")
        self.requires("glaze/2.9.5")
        self.requires("entt/4.0.0")
        self.requires("taskflow/4.0.0")
        if self.options.with_tests:
            self.test_requires("gtest/1.15.0")

    def layout(self):
        cmake_layout(self)

    def generate(self):
        toolchain = CMakeToolchain(self)
        toolchain.variables["BAKUON_BUILD_TESTS"] = bool(self.options.with_tests)
        toolchain.generate()
        CMakeDeps(self).generate()
