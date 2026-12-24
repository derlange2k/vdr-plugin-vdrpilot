/*
 * http.h: A small HTTP server for playlists, segments and status
 *
 * See the README file for copyright information and how to reach the author.
 */

#ifndef __VDRPILOT_HTTP_H
#define __VDRPILOT_HTTP_H

#include <functional>
#include <set>
#include "api.h"
#include "picture.h"
#include "session.h"

class HttpServer {
public:
  typedef std::function<bool(uint32_t Address)> AccessCheck; // IPv4, network byte order
private:
  struct Request {
    std::string method, path, query, client, address;
    uint32_t ip = 0;
    bool keepAlive = true;
    bool fromPage = false; // sent by a web page
  };
  struct Response {
    int status = 200;
    std::string type = "application/json";
    std::string body;
    SegmentData data; // used instead of 'body' if set
    int maxAge = 0;
  };
  SessionManager &manager;
  PictureGrabber &grabber;
  Api *api;
  AccessCheck allowed;
  int listener = -1;
  std::thread thread;
  std::atomic<bool> stopping{ false };
  std::mutex mutex;
  std::condition_variable finished;
  std::set<int> connections;
  std::mutex pictureMutex; // only one picture of a recording at a time
  void Accept(void);
  void Serve(int Socket, uint32_t Ip, bool Allowed);
  Response Handle(const Request &Request);
  Response HandleApi(const Request &Request, const std::vector<std::string> &Path);
  Response HandleRecording(const Request &Request, const std::vector<std::string> &Path);
  static Response Error(int Status, const std::string &Code, const std::string &Message);
public:
  HttpServer(SessionManager &Manager, PictureGrabber &Grabber, AccessCheck Allowed, Api *Api = NULL);
  ~HttpServer();
  bool Start(int Port);
  void Stop(void);
};

#endif //__VDRPILOT_HTTP_H
