"""Run the actual fixture qualification against an isolated synthetic account."""
import argparse
from pathlib import Path
import subprocess
import tempfile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--idf", type=Path, required=True)
    args = parser.parse_args()
    here = Path(__file__).resolve().parent
    firmware = here.parents[1]
    cjson = args.idf / "components/json/cJSON"
    implementation = (firmware / "src/helpers/catalog_key_qualification.cpp").read_text()
    # Use the real reader account/record checks with a replacement HTTP Service.
    begin = implementation.index("const char *field(")
    end = implementation.index("\n#else\n", begin)
    with tempfile.TemporaryDirectory() as dirname:
        work = Path(dirname)
        (work / "qualification.inc").write_text(implementation[begin:end])
        obj = work / "cjson.o"
        subprocess.run(["cc", "-O1", "-c", cjson / "cJSON.c", "-o", obj], check=True)
        binary = work / "fixture"
        subprocess.run(["c++", "-std=c++23", "-O1", "-g", "-fsanitize=address,undefined",
                        "-I", cjson, "-I", work, "-I", firmware / "src", here / "host.cpp",
                        obj, "-o", binary], check=True)
        subprocess.run([binary], check=True)


if __name__ == "__main__":
    main()
