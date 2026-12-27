#!/bin/sh
# Register a GitLab runner; its configuration is kept in ~/.local/gitlab-runner-config.

docker run --rm -it -v "${HOME}/.local/gitlab-runner-config:/etc/gitlab-runner" gitlab/gitlab-runner register
