"""========Ayarlar:========"""

"""Kamera ayarları"""
camera = "/dev/video2"
cam_width = 640
cam_height = 480

"""Model ayarları"""
imgsz = 640
confidence = 0.3
frame_skip = 2
device = "cpu" #cuda | cpu

"""ESP32 ayarları"""
port = "/dev/ttyACM1"
ser_conn = True
gaz_sinir = 100

"""Debug ayarları"""
debug = False
show_fps = True

"""========================"""

import subprocess

import dashboard
from flask import Flask, Response
import cvai
import time
import logging
import queue
import threading
import serial
import cmd
from ultralytics import YOLO
from collections import deque
import os

if device == "cuda":
    model = YOLO("models/new/best.pt")
elif device == "cpu":
    model = YOLO("models/new/best_openvino_model")


app = Flask(__name__)
app.register_blueprint(dashboard.bp)
cvaim = cvai.Main(model, confidence, frame_skip, imgsz, device, camera, show_fps, True, cam_width, cam_height)

if ser_conn:
    try:
        m_esp = serial.Serial(port=port, baudrate=115200, timeout=1)
    except:
        try:
            subprocess.run(f"sudo chmod a+rw {port}", shell=True)
            m_esp = serial.Serial(port=port, baudrate=115200, timeout=1)
        except Exception as e:
            if debug:
                print(f"ESP32 bağlantısı kurulamadı: {e}")
            dashboard.log("error", f"ESP32 bağlantısı kurulamadı: {e}")
            ser_conn = False



@app.route("/video")
def video():
    return Response(cvaim.generate_frames(), mimetype='multipart/x-mixed-replace; boundary=frame')

def dash_th():
    while cvaim.running:
        
        try:
            komut = dashboard.komut_kuyrugu.get_nowait()
        except queue.Empty:
            time.sleep(0.01)
            continue

        komut_id = komut["id"]

        try:
            sonuc = cmd.komut_calistir(komut["value"])
            dashboard.sonuclar[komut_id] = sonuc
        except Exception as e:
            dashboard.sonuclar[komut_id] = {
                "error": str(e)
            }


from collections import deque
import time

def detect_th():
    empty_count = 0
    radar_d = -1
    add_info = 0
    active_region = None

    history = deque(maxlen=10)

    while cvaim.running:
        regions = cvaim.detected_regions

        detected = None

        if "LEFT" in regions:
            detected = "LEFT"
        elif "CENTER" in regions:
            detected = "CENTER"
        elif "RIGHT" in regions:
            detected = "RIGHT"

        history.append(detected)

        counts = {
            "LEFT": history.count("LEFT"),
            "CENTER": history.count("CENTER"),
            "RIGHT": history.count("RIGHT")
        }

        confirmed = None

        for region, count in counts.items():
            if count >= 7:
                confirmed = region
                break

        if confirmed:
            empty_count = 0
            dashboard.durum["alarm"] = True
            if add_info == 1:
                add_info = 0
                if confirmed == "LEFT":
                    dashboard.algilama("Sol bölgede yangın algılandı!")
                elif confirmed == "CENTER":
                    dashboard.algilama("Orta bölgede yangın algılandı!")
                elif confirmed == "RIGHT":
                    dashboard.algilama("Sağ bölgede yangın algılandı!")

            radar_angles = {
                "LEFT": 300,
                "CENTER": 0,
                "RIGHT": 60
            }

            angle = radar_angles[confirmed]

            if active_region != confirmed:

                # Önceki yangın yönünü kapat
                if active_region is not None:
                    m_esp.write(
                        f"{active_region},0\n".encode("utf-8")
                    )

                # Yeni yangın yönünü aktif et
                if ser_conn:
                    m_esp.write(
                        f"{confirmed},1\n".encode("utf-8")
                    )

                active_region = confirmed

                if debug:
                    print(f"{confirmed} bölgesinde yangın doğrulandı!")

            if radar_d != angle:
                dashboard.durum["radar"] = [angle]
                radar_d = angle

        else:
            empty_count += 1

            if empty_count >= 3 and radar_d != -1:

                # Aktif yangın algılamasını kapat
                if active_region is not None:
                    dashboard.durum["alarm"] = False
                    if ser_conn:
                        m_esp.write(
                            f"{active_region},0\n".encode("utf-8")
                        )

                    if debug:
                        print(f"{active_region} bölgesindeki yangın algılaması sona erdi!")

                    active_region = None

                dashboard.durum["radar"] = []
                radar_d = -1
                add_info = 1

                # Yeni algılama için geçmişi temizle
                history.clear()

        time.sleep(0.02)

old_val = 0

def serial_th():
    global old_val
    time.sleep(2)  # ESP32'nin başlatılmasını bekle
    while cvaim.running and ser_conn:
        data = m_esp.readline().decode("utf-8").strip()
        if not data:
            continue

        try:
            temp, gas = (int(value) for value in data.split(","))
        except ValueError:
            dashboard.log("warning", f"{data}")
            continue

        ####TAM BURAYA
        if gas - old_val > gaz_sinir:
            gaz = True
        else:
            gaz = False

        old_val = gas


        dashboard.durum["temp"] = temp
        dashboard.gaz_kontrol(gaz)
        if debug:
            print(f"Temp: {temp}, Gas: {'VAR' if gaz else 'YOK'}")

if __name__ == "__main__":
    logging.getLogger("werkzeug").setLevel(logging.WARNING)
    dash_t = threading.Thread(target=dash_th, daemon=True)
    detect_t = threading.Thread(target=detect_th, daemon=True)
    serial_t = threading.Thread(target=serial_th, daemon=True)
    try:
        cvaim.start()
        dash_t.start()
        detect_t.start()
        serial_t.start()
        app.run(host="0.0.0.0", port=5000, threaded=True)
    except KeyboardInterrupt:
        cvaim.stop()
        dash_t.join()
        detect_t.join()
        serial_t.join()
        if ser_conn:
            m_esp.close()
