FROM python:3.12-alpine
WORKDIR /app
COPY pager_server.py .
ENV PAGER_HOST=0.0.0.0 PAGER_PORT=8787 PYTHONUNBUFFERED=1
USER nobody
EXPOSE 8787
CMD ["python", "-I", "pager_server.py"]
