#!/bin/sh
# Batch-restack all night burst sessions in /config/allsky/night/
# Uses curl -G so URL paths and query strings are never mangled by copy/paste tools.

NIGHT_DIR="/config/allsky/night"
HOST="127.0.0.1:8090"
ENDPOINT="/restack"

# Loop through every session directory in chronological order
for dir in $(ls -1dt "${NIGHT_DIR}"/*); do
    [ -d "$dir" ] || continue
    session=$(basename "$dir")

    # Grab the first light_*.fits file in this session to extract its exact EXPTIME
    first_fits=$(ls -1 "${dir}"/light_*.fits 2>/dev/null | head -n 1)
    if [ -z "$first_fits" ]; then
        echo "Skipping ${session} (no light_*.fits files)"
        continue
    fi

    # Read the 2880-byte FITS primary header and parse EXPTIME (defaults to 8.12 if missing)
    exptime=$(head -c 2880 "$first_fits" | fold -w 80 | grep "^EXPTIME" | cut -d'=' -f2 | cut -d'/' -f1 | tr -d ' ')
    [ -z "$exptime" ] && exptime="8.12"

    echo "Restacking session ${session} (EXPTIME=${exptime}s)..."
    curl -s -X POST -G -d "session=${session}" -d "exp=${exptime}" "http://${HOST}${ENDPOINT}"
    echo ""

    # Wait 6 seconds between sessions so background stacking threads finish cleanly
    sleep 6
done

echo "All night sessions queued!"
