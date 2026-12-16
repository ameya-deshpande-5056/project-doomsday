PROJECT DOOMSDAY - integrity checker

verify_sha256sums.sh [DOOMSDAY dir]

Tries, in order:
  1. application/linux/doomsday verify-package .   (same SHA-256 code as the app)
  2. sha256sum -c SHA256SUMS                    (coreutils)
  3. python3 hashlib implementation             (standard library only)

To verify a single model or file:
  doomsday verify /path/to/model.gguf
  doomsday verify /path/to/model.gguf --sha256 <expected-hex>
  sha256sum /path/to/file

SHA256SUMS lists every packaged file except SHA256SUMS itself. Missing or mismatched
files cause a non-zero exit status.
