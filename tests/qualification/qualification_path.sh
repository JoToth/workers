#!/usr/bin/env bash
# Extend only the qualification process environment, preserving caller priority.
for workers_dir in /usr/local/sbin /usr/sbin /sbin; do
  case ":$PATH:" in *":$workers_dir:"*) ;; *) PATH="$PATH:$workers_dir";; esac
done
unset workers_dir
export PATH
