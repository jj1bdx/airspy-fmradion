# Installing the latest libsndfile

airspy-fmradion requires libsndfile 1.1 or later, which supports the MP3 output file capability (`-C`). CMake stops at configure time with an older version.

The WAV header check of the File Source driver (`-t filesource`) follows the header parser of libsndfile 1.2.2. Other versions have not been checked against it; with them, use input files from trusted sources only.

## MP3 capability

* libsndfile 1.1 and later is MP3-capable when LAME is installed.
* libsndfile 1.0.31, the stock version for Ubuntu 22.04.4 LTS, *does not have* MP3 handling capability.

## For macOS: use Homebrew

```sh
brew install libsndfile
```

## Installing the latest libsndfile on Linux

### For Ubuntu 22.04.4 LTS

You need to install at least the related MP3 library:

```sh
sudo apt install lame libmp3lame-dev
```

Use the following cmake command in the `CMakeBuild/` directory:

```sh
cmake .. -DCMAKE_EXPORT_COMPILE_COMMANDS=ON \
      -DBUILD_SHARED_LIBS=ON \
      -DBUILD_TESTING=ON
```

[End of memorandum]
