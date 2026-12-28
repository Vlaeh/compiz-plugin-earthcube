# earthcube

A Compiz 0.9.14.x plugin that draws a rotating, textured Earth inside the desktop cube.

## Build dependencies (Debian/Ubuntu)

    sudo apt install build-essential cmake pkg-config compiz-dev libboost-dev \
         libglu1-mesa-dev libxml2-dev libprotobuf-dev protobuf-compiler \
         libcurl4-openssl-dev

(Package names vary by distro; `compiz-dev` provides the CMake `Compiz` module and headers)

## Build & install

A local installation of the plugin can be done using:

```sh
  mkdir build
  cd build
  cmake ..
  make install
```

Configuration is done using "CompizConfig Settings Manager" (ccsm).

Recent version prevent modifying configured default options if schama has not been installed as part of the system global schema.
To install the configuraiton schema, run

```sh
  sudo cp "$HOME"/.config/compiz-1/gsettings/schemas/org.compiz.earthcube.gschema.xml /usr/share/glib-2.0/schemas/
  sudo glib-compile-schemas --targetdir=/usr/share/glib-2.0/schemas/ /usr/share/glib-2.0/schemas/
```

Restarting compiz might be required to take configuration changes into account:

```sh
  compiz --replace &
```

![Configuration screenshot](EarthCubeSettings.png)


## Uninstall

To uninstall local files, run:

```sh
  make -f CMakeFiles/uninstall.dir/build.make uninstall
```

If configuraiton has been installed as part of the system global schema, run:

```sh
  sudo rm -f /usr/share/glib-2.0/schemas/org.compiz.earthcube.gschema.xml
  sudo glib-compile-schemas --targetdir=/usr/share/glib-2.0/schemas/ /usr/share/glib-2.0/schemas/  
```

## License

This program is free software; you can redistribute it and/or modify it under
the terms of the GNU General Public License as published by the Free Software
Foundation; either version 2 of the License, or (at your option) any later
version. See [LICENSE](LICENSE).

## Credits

- `day_BlueMarble.png`, `night_BlackMarble.png`: NASA Earth Observatory
  (Blue Marble / Black Marble), modified.
- `day.png`, `night.png`, `clouds.png`: from the
  [Compiz Earth plugin](https://github.com/matijaskala/compiz-earth) by
  Maxime Wack, ported to Compiz 0.9 by Matija Skala (GPL-2.0-or-later), also
  distributed in
  [compiz-plugins-experimental](https://gitlab.com/compiz/compiz-plugins-experimental).
- Live clouds: [live-cloud-maps](https://github.com/matteason/live-cloud-maps)
  by Matt Eason. Contains modified EUMETSAT data.
- Temperature and wind: NOAA/NCEP Global Forecast System (GFS).
