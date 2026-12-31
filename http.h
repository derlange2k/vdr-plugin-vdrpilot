/*
 * http.h: A small HTTP server for playlists, segments and status
 *
 * See the README file for copyright information and how to reach the author.
 */

#ifndef __VDRPILOT_HTTP_H
#define __VDRPILOT_HTTP_H

#include <functional>
#include <map>
#include <set>
#include "api.h"
#include "channellogo.h"
#include "picture.h"
#include "teletext.h"
#include "session.h"

class HttpServer {
public:
  typedef std::function<bool(uint32_t Address)> AccessCheck; // IPv4, network byte order
private:
  struct Connection {
    bool allowed = false;
    bool waiting = true;     // for a request
    bool closing = false;    // makes room for another connection
    Clock::time_point since; // when it started waiting
  };
  struct Request {
    std::string method, path, query, client, address;
    uint32_t ip = 0;
    bool keepAlive = true;
    std::string host;      // the name the client has used for this server
    std::string forwardedHost; // the same if there is a reverse proxy
    std::string origin;    // the web page that has sent this request
    std::string knownTag;  // of the file the client already has
    std::string body;
    bool badBody = false;  // too large, incomplete or without a length
  };
  struct Response {
    int status = 200;
    std::string type = "application/json";
    std::string body;
    SegmentData data; // used instead of 'body' if set
    int maxAge = 0;
    bool revalidate = false; // the client may keep it, but has to ask whether it's current
    std::string header; // additional lines
  };
  SessionManager &manager;
  PictureGrabber &grabber;
  Api *api;
  TeletextService *teletext = NULL;
  ChannelLogos *logos = NULL;
  AccessCheck allowed;
  int listener = -1;
  std::thread thread;
  std::atomic<bool> stopping{ false };
  std::mutex mutex;
  std::condition_variable finished;
  std::map<int, Connection> connections; // by socket
  std::set<std::string> hostNames;
  std::string webDirectory;
  std::mutex pictureMutex; // only one picture of a recording at a time
  std::mutex clipMutex;    // the same for clips, which take longer
  void Accept(void);
  bool MakeRoom(bool Allowed);
  bool KnownName(const std::string &Host) const;
  bool KnownHost(const Request &Request) const;
  bool OwnPage(const Request &Request) const;
  void Serve(int Socket, uint32_t Ip, bool Allowed);
  Response Handle(const Request &Request);
  Response HandleApi(const Request &Request, const std::vector<std::string> &Path);
  Response HandleRecording(const Request &Request, const std::vector<std::string> &Path);
  Response HandleFile(const Request &Request, const std::vector<std::string> &Path);
  Response SendFile(const Request &Request, const std::string &Name, const char *Type);
  static Response Error(int Status, const std::string &Code, const std::string &Message);
public:
  HttpServer(SessionManager &Manager, PictureGrabber &Grabber, AccessCheck Allowed, Api *Api = NULL);
  ~HttpServer();
  // Browsers may only use this name, besides IP addresses and local names. To be
  // called before Start().
  void AddHostName(const std::string &Name);
  // Delivers the web app in this directory, whose pages may then control VDR. To be
  // called before Start().
  void SetWebDirectory(const std::string &Directory) { webDirectory = Directory; }
  // To be called before Start().
  void SetTeletext(TeletextService *Teletext) { teletext = Teletext; }
  // To be called before Start().
  void SetLogos(ChannelLogos *Logos) { logos = Logos; }
  bool Start(int Port);
  void Stop(void);
};

#endif //__VDRPILOT_HTTP_H
