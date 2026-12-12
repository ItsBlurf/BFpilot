# Mozilla CA certificate bundle

`cacert.pem` is the Mozilla root certificate list in PEM form, as published by
the curl project at https://curl.se/ca/cacert.pem (data under MPL-2.0).
BFpilot embeds it to verify HTTPS servers. `cacert.pem.sha256` is the published
checksum for this exact file. Refresh both files together.
