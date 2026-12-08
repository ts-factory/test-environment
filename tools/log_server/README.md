# Setup Web server for logs storage

Pretty often testing logs should be shared amoung many developers.
However, human-readable representation takes a lot of disk space
especially when all formats (HTML, JSON, text) are stored for all
available test runs.

Web server (e.g. apache2) plus CGI scripts allow to store compressed
raw logs only and generate everything else upon request.

``te-logs-index.sh`` adds fake entries in addition to regular files
for files which could be generated from availabe raw logs.

``te-logs-error404.sh`` generates requested log file if it is missing.

Generated files may be removed periodically (e.g. in a few days after
creation) to save disk space.

``setup.sh`` should be run with super-user rights to setup log storage.
The scripts supports option `-n` to see commands which the script would
do. The script generates Apache2 configuration snippet to be added to
your configuration.


## Publishing logs

Typically logs are published on a dedicated server and structured in
some way. User should not be aware of the structure. User should
just provide meta data and raw logs in the most compact format.

Script ``publish-logs-unpack.sh`` provides a way to enfornce
recommended structure. It could be used in two ways:
 - check incoming directory for available log files anb publish it;
 - publish specified log files.

It should be wrappeed on your server in a helper script which
enforces options. The wrapper could be added to sudo rules
to be able to run it on behalf of appropriate user.

In incoming directory mode, the script removes processed files
from incoming directory. Just delete or move bad files to
specified directory to be able to process it later.

Input file is always a GNU tar archieve with two mandatory files
(``meta_data.json`` and ``raw_log_bundle.tpxz``) and few other
allowed files. See script for details.

With option `-j` the script prints the result of every file as one
JSON line on stdout and everything else on stderr. The exit status is
0 for ok and resend, 1 for error.

| Result                                        | When                      |
|-----------------------------------------------|---------------------------|
| `{"status": "ok", "path": "<subpath>"}`       | published                 |
| `{"status": "resend"}`                        | live tar: send everything |
| `{"status": "error", "message": "..."}`       | the file is refused       |
| `{"status": "error", ..., "fault": "server"}` | the server failed         |
| `{"status": "error", ..., "retry": true}`     | busy, send it again later |

A file is refused when it is not a GNU tar, has entries that are not
allowed or belongs to a run that is published already. The server
fails when it cannot create a staging directory, extract the tar,
compute checksums, open a lock file or store the result. Busy means
that another call held a lock for too long; nothing was changed. An
HTTP front end may answer these three with 400, 500 and 503 and keep
only refused files for a look later.


### Live tars

A run published live sends live tars while it is going. A live tar is
a tar with ``live_manifest.json``; it also has ``meta_data.json``,
``bublik.json`` (results so far), fragments of the raw log bundle that
are new or changed under ``live/`` and new or changed attachments
under ``attachments/``. The manifest lists every fragment and
attachment the run directory must hold after the tar, with size and
SHA-256.

The script applies a live tar to the run directory under an exclusive
lock on ``<run>/.live.lock`` (readers of the fragments take it
shared): fragments go to ``raw_log_bundle.live/``, attachments to
``attachments/``, and what is not in the manifest is removed. The tar
is extracted to a staging directory and checked against the manifest
first; if a file is missing or differs, the run directory is left as
it was and the answer is "resend", so that the sender sends everything
next time. A tar whose sequence number is not greater than the one of
the stored manifest gets "resend" too, unless it carries every file it
lists (a restarted sender starts again from 1). On success generated
files are removed (they are generated again from the new state).

Then, with the run directory lock released, Bublik import is
requested, unless the import requested for the previous tar is still
in flight: option `-S` gives the Bublik URL to ask; without it import
is always requested. Two imports of one run at once could duplicate
its results, so these decisions are serialized by
``<run>/.live_import.lock``; ``<run>/.live_import`` keeps the task ID
of the last import.

A live tar for a run that has ``.done`` is refused. The normal tar of
a live run replaces the live state under the same lock, so the run
directory ends up as if the run was published only at the end. It is
extracted to a staging directory first, the bundle is moved in before
the live state is removed, and ``.done`` is created last: a normal tar
that fails or is cut short may be sent again. Its import waits for an
import in flight, at most `TE_LOGS_IMPORT_WAIT` seconds (100 by
default). ``.live_import`` stays until the import is requested
successfully; while it is there, the normal tar sent again requests the
import (and the answer is "ok") instead of being refused as already
published. If the request fails (Bublik cannot be reached), the answer
is still "ok", since the logs are published, but the final import is
owed until the tar is sent again. Copies of the final tar sent at the
same time request the import once.

The HTTP client and proxy timeouts must allow for the worst case of
one call: waiting for the run directory lock (60 seconds), for the
import lock (40), for an import in flight (100) and for the import
request (20), that is 220 seconds, plus the time to extract the tar.
Each layer above waits longer than the one below it; the Bublik
logs-publish setup uses 280 seconds in its upload CGI, 300 in Apache
and nginx, 330 in the python-ts client (`curl --max-time`) and 360 in
`scripts/te_live_publish` for the publish script.


### Synchronous publishing via SSH

If users have SSH login to the logs server, logs should be copied
to the server via SSH/SCP and helper script `publish-incoming-logs`
generated by setup should be executed with path to uploaded logs file
to publish it. If login user differs from logs storage user, the
execution should be done under logs storage owner using `sudo`
(should be tweaked to allow it).


### Asynchronous publishing via SFTP

If you don't want to give users SSH login to the logs server, you still
can setup publishing in asynchronous manner. In this cast users will
have write-only SFTP access and periodic cron job should be used to
pick up and publish logs uploaded via SFTP.

See `te-logs-sftp` file for details.
