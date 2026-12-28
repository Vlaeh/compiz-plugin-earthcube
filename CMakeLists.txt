cmake_minimum_required (VERSION 3.17)

project (earthcube C CXX)

find_package (Compiz REQUIRED)
find_package (OpenGL REQUIRED)

include (CompizPlugin)

compiz_plugin (earthcube PLUGINDEPS composite opengl cube PKGDEPS libcurl pangocairo LIBRARIES GL pthread)


