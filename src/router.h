#ifndef ROUTER_H
#define ROUTER_H

#include "http_parser.h"
#include "http_response.h"

response *handle_request(const request_body *req_body,
                         request_params *req_params,
                         const server_opts *srv_opts);

char match_root_endpoint(const char *url);
char match_echo_endpoint(const char *url);

char match_file_srv_endpoint(const char *url, unsigned int file_srv_mounted);
server_opts *get_server_opts(int argc, char **argv);

response *handle_request(const request_body *req_body,
                         request_params *req_params,
                         const server_opts *srv_opts);

#endif
