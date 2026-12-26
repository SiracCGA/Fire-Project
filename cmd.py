import subprocess

def komut_calistir(deger):
    sonuc = subprocess.run(deger, shell=True, capture_output=True, text=True)
    return sonuc.stdout  # Sadece komutun ürettiği metni döndürür