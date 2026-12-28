/*
 * earthcube - background download of a live cloud map
 */

#include "clouddownload.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <curl/curl.h>

CloudDownloader::CloudDownloader () :
    finished (false),
    abort (false),
    ok (false)
{
    curl_global_init (CURL_GLOBAL_DEFAULT);
}

CloudDownloader::~CloudDownloader ()
{
    if (thread.joinable ())
    {
        abort = true;   /* makes libcurl give up at its next progress call */
        thread.join ();
    }

    curl_global_cleanup ();
}

void
CloudDownloader::start (const std::string &url, const std::string &file)
{
    if (thread.joinable ())
        return;

    finished = false;
    abort    = false;
    thread   = std::thread (&CloudDownloader::run, this, url, file);
}

bool
CloudDownloader::poll (bool &success, std::string &error)
{
    if (!thread.joinable () || !finished)
        return false;

    thread.join ();
    success = ok;
    error   = message;
    return true;
}

/* Whether the file starts like a PNG or a JPEG image. Some servers answer a
 * missing file with an HTML page and status 200, which must not replace a
 * good map. */
static bool
looksLikeImage (const std::string &file)
{
    static const unsigned char png[8]  = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n' };
    static const unsigned char jpeg[3] = { 0xff, 0xd8, 0xff };
    unsigned char head[8] = { 0 };

    FILE *f = fopen (file.c_str (), "rb");
    if (!f)
        return false;
    size_t n = fread (head, 1, sizeof (head), f);
    fclose (f);

    return (n >= sizeof (png)  && std::equal (png,  png  + sizeof (png),  head)) ||
           (n >= sizeof (jpeg) && std::equal (jpeg, jpeg + sizeof (jpeg), head));
}

static int
progressCallback (void *data, curl_off_t, curl_off_t, curl_off_t, curl_off_t)
{
    /* Non-zero aborts the transfer. */
    return *static_cast<std::atomic<bool> *> (data) ? 1 : 0;
}

void
CloudDownloader::run (std::string url, std::string file)
{
    std::string part = file + ".part";
    ok = false;
    message.clear ();

    std::error_code ec;
    std::filesystem::create_directories (
        std::filesystem::path (file).parent_path (), ec);

    FILE *out = fopen (part.c_str (), "wb");
    CURL *curl = out ? curl_easy_init () : NULL;

    if (!out)
        message = "cannot write " + part;
    else if (!curl)
        message = "cannot initialise libcurl";
    else
    {
        char errbuf[CURL_ERROR_SIZE] = "";

        curl_easy_setopt (curl, CURLOPT_URL, url.c_str ());
        curl_easy_setopt (curl, CURLOPT_WRITEDATA, out);   /* default writer: fwrite */
        curl_easy_setopt (curl, CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt (curl, CURLOPT_FAILONERROR, 1L);  /* HTTP >= 400 is an error */
        curl_easy_setopt (curl, CURLOPT_CONNECTTIMEOUT, 30L);
        curl_easy_setopt (curl, CURLOPT_TIMEOUT, 600L);
        curl_easy_setopt (curl, CURLOPT_NOSIGNAL, 1L);     /* we are in a thread */
        curl_easy_setopt (curl, CURLOPT_USERAGENT, "earthcube-compiz-plugin");
        curl_easy_setopt (curl, CURLOPT_ERRORBUFFER, errbuf);
        curl_easy_setopt (curl, CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt (curl, CURLOPT_XFERINFOFUNCTION, progressCallback);
        curl_easy_setopt (curl, CURLOPT_XFERINFODATA, &abort);

        CURLcode res = curl_easy_perform (curl);

        if (res != CURLE_OK)
            message = errbuf[0] ? errbuf : curl_easy_strerror (res);
        else
            ok = true;
    }

    if (curl)
        curl_easy_cleanup (curl);

    if (out && fclose (out) != 0 && ok)
    {
        ok      = false;
        message = "cannot write " + part;
    }

    if (ok && !looksLikeImage (part))
    {
        ok      = false;
        message = "the server did not send an image (wrong URL?)";
    }

    /* Replace the map in one step, so the main thread never reads a
     * half-written file. */
    if (ok)
    {
        std::filesystem::rename (part, file, ec);
        if (ec)
        {
            ok      = false;
            message = "cannot rename " + part + ": " + ec.message ();
        }
    }

    if (!ok)
        std::filesystem::remove (part, ec);

    finished = true;
}
