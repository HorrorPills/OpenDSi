BearSSL 0.6 by Thomas Pornin (https://bearssl.org), MIT licence: LICENSE.txt.
Only the files that the updater (src/updater/) needs: a TLS 1.2 client with one cipher (ECDHE-RSA, X25519, ChaCha20-Poly1305) and the RSA check of our releases. The files are not changed; src/updater/build.sh adds short breaks to the long calculations in a temporary copy.
