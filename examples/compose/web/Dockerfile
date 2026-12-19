FROM python:3.14-alpine
RUN pip install --no-cache-dir redis "psycopg[binary]"
COPY app.py /
CMD ["python3", "/app.py"]
