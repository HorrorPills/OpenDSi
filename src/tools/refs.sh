# sourced: ref <id> prints the CRC of test <id> from refs.txt
ref() { awk -v i="$1" '$1==i{print $3}' "$(dirname "${BASH_SOURCE[0]}")/refs.txt"; }
