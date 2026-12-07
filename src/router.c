#include "router.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FWD_SLASH_ASCII 47
#define DELIMITER "/"
#define ROOT_URI "/"
#define ECHO_URI "/echo"
#define USER_AGENT_URI "/user-agent"
#define FILES_URI "/files/"

char match_root_endpoint(const char *url) { return strcmp(url, ROOT_URI) == 0; }
char match_echo_endpoint(const char *url) {
  size_t prefix_len = strlen(ECHO_URI);
  if (strncmp(url, ECHO_URI, prefix_len) != 0) {
    return 0;
  }

  unsigned char next = (unsigned char)url[prefix_len];
  return (next != '\0' && isspace(next)) || next == FWD_SLASH_ASCII;
}

char match_user_agent_endpoint(const char *url) {
  return strcmp(url, USER_AGENT_URI) == 0;
}

char match_file_srv_endpoint(const char *url, unsigned int file_srv_mounted) {
  return strncmp(url, FILES_URI, strlen(FILES_URI)) == 0 && file_srv_mounted;
}

server_opts *get_server_opts(int argc, char **argv) {
  server_opts *opts = malloc(sizeof(*opts));

  if (opts == NULL) {
    return NULL;
  }

  opts->file_path = NULL;
  opts->file_srv_mounted = 0;

  if (argc >= 3 && strcmp(argv[1], "--directory") == 0) {
    const char *orig_path = argv[2];
    size_t len = strlen(orig_path);
    char *path = NULL;

    if (len > 0 && orig_path[len - 1] != '/') {
      path = malloc(len + 2);

      if (path == NULL) {
        fprintf(stderr, "Malloc failed\n");
        free(opts);
        return NULL;
      }

      memcpy(path, orig_path, len);
      path[len] = '/';
      path[len + 1] = '\0';
    } else {
      path = malloc(len + 1);

      if (path == NULL) {
        free(opts);
        fprintf(stderr, "Malloc failed\n");
        return NULL;
      }

      memcpy(path, orig_path, len + 1);
    }

    opts->file_path = path;
    opts->file_srv_mounted = 1;
  }

  return opts;
}

response *handle_request(const request_body *req_body,
                         request_params *req_params,
                         const server_opts *srv_opts) {
  const char *method = req_params->method;
  char *url = req_params->url;
  const char *compression = req_params->compression;
  unsigned int close_connection = req_params->close_connection;

  if (method == NULL) {
    return NULL;
  }

  if (url == NULL) {
    return make_response("", HTTP_NOT_FOUND, MIME_TEXT, compression,
                         close_connection);
  }

  if (match_root_endpoint(url)) {
    return make_response("", HTTP_OK, MIME_TEXT, compression, close_connection);
  }

  if (match_echo_endpoint(url)) {
    (void)strtok(url, DELIMITER);

    const char *echoed = strtok(NULL, DELIMITER);

    if (echoed == NULL) {
      return make_response("", HTTP_OK, MIME_TEXT, compression,
                           close_connection);
    }

    return make_response(echoed, HTTP_OK, MIME_TEXT, compression,
                         close_connection);
  }

  if (match_user_agent_endpoint(url)) {
    const char *user_agent =
        req_params->user_agent != NULL ? req_params->user_agent : "";

    return make_response(user_agent, HTTP_OK, MIME_TEXT, compression,
                         close_connection);
  }

  if (match_file_srv_endpoint(url, srv_opts->file_srv_mounted)) {
    (void)strtok(url, DELIMITER);
    const char *filename = strtok(NULL, DELIMITER);

    if (filename == NULL) {
      return make_response("", HTTP_NOT_FOUND, MIME_TEXT, compression,
                           close_connection);
    }

    const char *mount_path = srv_opts->file_path;

    size_t needed = strlen(mount_path) + strlen(filename) + 1;

    char *full_path = malloc(needed);

    if (full_path == NULL) {
      fprintf(stderr, "Malloc failed\n");
      return NULL;
    }

    snprintf(full_path, needed, "%s%s", mount_path, filename);

    if (strcmp(method, "GET") == 0) {
      FILE *fp = fopen(full_path, "r");

      if (fp == NULL) {
        free(full_path);

        return make_response("", HTTP_NOT_FOUND, MIME_TEXT, compression,
                             close_connection);
      }

      if (fseek(fp, 0, SEEK_END) != 0) {
        free(full_path);
        fclose(fp);
        return make_response("", HTTP_NOT_FOUND, MIME_TEXT, compression,
                             close_connection);
      }

      long fsize = ftell(fp);

      if (fsize < 0) {
        free(full_path);
        fclose(fp);
        return make_response("", HTTP_NOT_FOUND, MIME_TEXT, compression,
                             close_connection);
      }

      size_t len = (size_t)fsize;

      rewind(fp);

      char *data = malloc(len + 1);

      if (data == NULL) {
        free(full_path);
        fclose(fp);
        fprintf(stderr, "Malloc failed\n");
        return NULL;
      }

      size_t nread = len > 0 ? fread(data, 1, len, fp) : 0;
      data[nread] = '\0';

      response *res = make_response(data, HTTP_OK, MIME_OCTET, compression,
                                    close_connection);

      fclose(fp);
      free(full_path);
      free(data);
      return res;
    } else if (strcmp(method, "POST") == 0) {
      if (req_body == NULL) {
        free(full_path);
        return make_response("", HTTP_BAD_REQUEST, MIME_TEXT, compression,
                             close_connection);
      }

      const char *body = req_body->body;

      FILE *fp = fopen(full_path, "w+");

      if (fp == NULL) {
        free(full_path);
        return make_response("", HTTP_BAD_REQUEST, MIME_TEXT, compression,
                             close_connection);
      }

      fwrite(body, 1, req_body->length, fp);
      fclose(fp);
      free(full_path);
      return make_response("", HTTP_CREATED, MIME_TEXT, compression,
                           close_connection);
    } else {
      free(full_path);
      return make_response("", HTTP_NOT_FOUND, MIME_TEXT, compression,
                           close_connection);
    }
  }

  return make_response("", HTTP_NOT_FOUND, MIME_TEXT, compression,
                       close_connection);
}
