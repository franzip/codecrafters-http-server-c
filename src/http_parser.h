#ifndef HTTP_PARSER_H
#define HTTP_PARSER_H

#include <stddef.h>
#include <sys/types.h>

typedef struct server_opts {
  char *file_path;
  unsigned int file_srv_mounted : 1;
} server_opts;

typedef struct request_body {
  size_t length;
  char *body;
  unsigned int partial : 1;
} request_body;

typedef struct request_params {
  char *url;
  char *method;
  char *compression;
  char *user_agent;
  unsigned int close_connection : 1;
} request_params;

ssize_t find_header_end(const char *buf, size_t len);
request_body *parse_buffered_request_body(char *buf_req, size_t len,
                                          size_t header_end);

request_params *parse_buffered_request_params(char *req_buf, size_t req_len,
                                              size_t header_end);
char *parse_encoding(char *req_buf, size_t req_len, size_t header_end);
char *parse_user_agent(char *req_buf, size_t header_end);
unsigned int should_close_connection(char *req_buf, size_t header_end);
void clean_req_body(request_body *req_body);
void clean_req_param(request_params *req_params);

#endif
