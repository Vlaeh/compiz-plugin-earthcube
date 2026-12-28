/*
 * earthcube - background download of a live cloud map
 *
 * The download runs in its own thread with libcurl, so Compiz never waits
 * on the network. Only the thread touches the network and the temporary
 * file; the main thread polls poll () and is told when a new map is in
 * place. Loading the texture (GL) stays on the main thread.
 */

#ifndef EARTHCUBE_CLOUDDOWNLOAD_H
#define EARTHCUBE_CLOUDDOWNLOAD_H

#include <atomic>
#include <string>
#include <thread>

class CloudDownloader
{
public:
    CloudDownloader ();
    ~CloudDownloader ();   /* aborts a running download and waits for it */

    /* Start downloading url to file (through file + ".part", renamed only
     * once complete). Does nothing if a download is already running. */
    void start (const std::string &url, const std::string &file);

    bool running () const { return thread.joinable (); }

    /* Call from the main thread. If a download has finished, reaps the
     * thread and returns true; success tells whether file was replaced
     * (on failure, error says why). Returns false while still running. */
    bool poll (bool &success, std::string &error);

private:
    void run (std::string url, std::string file);

    std::thread       thread;
    std::atomic<bool> finished;
    std::atomic<bool> abort;
    bool              ok;      /* written by the thread before finished */
    std::string       message; /* idem */
};

#endif
