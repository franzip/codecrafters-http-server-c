#include "http_parser.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Returns starting index of "\r\n\r\n" in buf[0 .. len), or -1 if not found.
ssize_t find_header_end(const char *buf, size_t len) {
  if (len < 4) {
    return -1;
  }
  for (size_t i = 0; i <= len - 4; i++) {
    if (buf[i] == '\r' && buf[i + 1] == '\n' && buf[i + 2] == '\r' &&
        buf[i + 3] == '\n') {
      return (ssize_t)i;
    }
  }
  return -1;
}

request_body *parse_buffered_request_body(char *buf_req, size_t len,
                                          size_t header_end) {
  request_body *result = malloc(sizeof(*result));
  if (result == NULL) {
    fprintf(stderr, "Malloc failed\n");
    return NULL;
  }

  result->length = 0;
  result->partial = 0;
  result->body = NULL;

  char saved = buf_req[header_end];
  buf_req[header_end] = '\0';

  char *content_ptr = strstr(buf_req, "Content-Length:");

  buf_req[header_end] = saved;

  if (content_ptr == NULL) {
    return result;
  }

  content_ptr += strlen("Content-Length:");

  while (*content_ptr == ' ' || *content_ptr == '\t') {
    content_ptr++;
  }

  size_t end = 0;

  while (content_ptr[end] != '\0' &&
         !isspace((unsigned char)content_ptr[end])) {
    // non-numerical value for the header
    if (!isdigit((unsigned char)content_ptr[end])) {
      free(result);
      return NULL;
    }
    end++;
  }

  char *end_ptr = NULL;

  // the actual numerical value for the header
  long parsed_size = strtol(content_ptr, &end_ptr, 10);

  if (parsed_size < 0) {
    free(result);
    return NULL;
  }

  result->length = (size_t)parsed_size;

  // skip \r\n\r\n
  size_t body_offset = header_end + 4;

  // current TCP frame does not contain the whole body
  if (body_offset + (size_t)parsed_size > len) {
    result->partial = 1;
    return result;
  }

  if (parsed_size > 0) {
    char *req_body = malloc((size_t)parsed_size);
    if (req_body == NULL) {
      free(result);
      return NULL;
    }
    memcpy(req_body, buf_req + body_offset, (size_t)parsed_size);
    result->body = req_body;
  } else {
    result->body = NULL;
  }

  return result;
}

request_params *parse_buffered_request_params(char *req_buf, size_t req_len,
                                              size_t header_end) {
  size_t i = 0;

  while (i < req_len && !isspace((unsigned char)req_buf[i])) {
    i++;
  }

  if (i == 0 || i == req_len) {
    return NULL;
  }

  char *method = malloc(i + 1);

  if (method == NULL) {
    fprintf(stderr, "Malloc failed\n");
    return NULL;
  }

  memcpy(method, req_buf, i);

  method[i] = '\0';

  while (i < req_len && isspace((unsigned char)req_buf[i])) {
    i++;
  }

  size_t start = i;

  while (i < req_len && !isspace((unsigned char)req_buf[i])) {
    i++;
  }

  if (i == start || i == req_len) {
    free(method);
    return NULL;
  }

  size_t end = i;

  char *url = malloc(end - start + 1);

  if (url == NULL) {
    free(method);
    fprintf(stderr, "Malloc failed\n");
    return NULL;
  }

  memcpy(url, req_buf + start, end - start);

  url[end - start] = '\0';

  char *encoding = parse_encoding(req_buf, req_len, header_end);

  char *user_agent = parse_user_agent(req_buf, header_end);

  unsigned int close_connection = should_close_connection(req_buf, header_end);

  request_params *req = malloc(sizeof(*req));

  if (req == NULL) {
    free(method);
    free(url);
    free(user_agent);
    fprintf(stderr, "Malloc failed\n");
    return NULL;
  }

  req->method = method;
  req->url = url;
  req->compression = encoding;
  req->user_agent = user_agent;
  req->close_connection = close_connection;

  return req;
}

char *parse_encoding(char *req_buf, size_t req_len, size_t header_end) {
  if (req_buf == NULL) {
    return NULL;
  }

  char saved = req_buf[header_end];
  req_buf[header_end] = '\0';

  char *encoding_ptr = strstr(req_buf, "Accept-Encoding:");

  req_buf[header_end] = saved;
  if (encoding_ptr == NULL) {
    return NULL;
  }

  encoding_ptr += strlen("Accept-Encoding:");
  while (*encoding_ptr == ' ' || *encoding_ptr == '\t') {
    encoding_ptr++;
  }

  size_t rem_len = (size_t)((req_buf + req_len) - encoding_ptr);
  size_t line_len = 0;
  while (line_len < rem_len && encoding_ptr[line_len] != '\0' &&
         encoding_ptr[line_len] != '\r' && encoding_ptr[line_len] != '\n') {
    line_len++;
  }

  char *buf = malloc(line_len + 1);
  if (buf == NULL) {
    fprintf(stderr, "Malloc failed\n");
    return NULL;
  }

  memcpy(buf, encoding_ptr, line_len);
  buf[line_len] = '\0';

  const char *result = NULL;
  const char *token = strtok(buf, ",");

  while (token != NULL) {
    while (*token != '\0' && isspace((unsigned char)*token)) {
      token++;
    }

    size_t len = strlen(token);
    while (len > 0 && isspace((unsigned char)token[len - 1])) {
      len--;
    }

    if (len == 4 && strncmp(token, "gzip", 4) == 0) {
      result = strdup("gzip");
      break;
    }

    token = strtok(NULL, ",");
  }

  free(buf);
  return (char *)result;
}

char *parse_user_agent(char *req_buf, size_t header_end) {
  if (req_buf == NULL || header_end == 0) {
    return NULL;
  }

  char saved = req_buf[header_end];
  req_buf[header_end] = '\0';
  char *headers = strstr(req_buf, "User-Agent:");
  req_buf[header_end] = saved;

  if (headers == NULL) {
    return NULL;
  }

  const char *ptr = headers + strlen("User-Agent:");
  const char *limit = req_buf + header_end;

  while (ptr < limit && (*ptr == ' ' || *ptr == '\t')) {
    ptr++;
  }

  const char *end = ptr;

  while (end < limit && *end != '\r' && *end != '\n') {
    end++;
  }

  size_t len = (size_t)(end - ptr);
  char *header = malloc(len + 1);
  if (header == NULL) {
    return NULL;
  }

  memcpy(header, ptr, len);
  header[len] = '\0';
  return header;
}

unsigned int should_close_connection(char *req_buf, size_t header_end) {
  if (req_buf == NULL) {
    return 1;
  }

  char saved = req_buf[header_end];
  req_buf[header_end] = '\0';

  char *conn_opt_ptr = strstr(req_buf, "Connection:");

  req_buf[header_end] = saved;

  if (conn_opt_ptr == NULL) {
    return 0;
  }

  conn_opt_ptr += strlen("Connection:");

  while (*conn_opt_ptr == ' ' || *conn_opt_ptr == '\t') {
    conn_opt_ptr++;
  }

  const char *close = "close";
  size_t i = 0;

  while (conn_opt_ptr[i] != '\0' && close[i] != '\0' &&
         !isspace((unsigned char)conn_opt_ptr[i])) {
    if (conn_opt_ptr[i] != close[i]) {
      return 0;
    }
    i++;
  }

  return 1;
}

void clean_req_param(request_params *req_params) {
  free(req_params->compression);
  free(req_params->method);
  free(req_params->url);
  free(req_params->user_agent);
  free(req_params);
}

void clean_req_body(request_body *req_body) {
  free(req_body->body);
  free(req_body);
}
