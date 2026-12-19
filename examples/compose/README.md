# A web application, PostgreSQL and Redis with Docker Compose

`compose.yaml` is an ordinary one; docker runs inside a linoxs environment.

```sh
build/host/linoxs create shop --image docker:dind -m 4G -p 8080:8080 -v "$PWD/examples/compose:/app:ro"
build/host/linoxs run shop /app/up
```

Then http://localhost:8080/ counts visits in both. Ctrl-C stops all of it; the
next `up` finds the images and the data again, which are on the environment's
disk. `linoxs shell shop` gives a shell for `docker ps`, `docker logs` and so on.

Publish each port of the application with `-p` when the environment is
created. The services' `-p` in `compose.yaml` only reaches the environment.
