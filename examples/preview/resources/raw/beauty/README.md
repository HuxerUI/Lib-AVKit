# Face beauty assets

`yunet.param` and `yunet.bin` are the same YuNet 2023mar ncnn model registered in `models/yunet/2023mar`. The bundled license is in `yunet_license.txt`.

`face_mesh.param` and `face_mesh.bin` are the `refiner/mediapipe_facemesh_478.ncnn.param` and `refiner/mediapipe_facemesh_478.ncnn.bin` files from the [face-pipeline-ncnn release](https://huggingface.co/lightcella/face-pipeline-ncnn/tree/b2d17949c8b23a443839f44dc8d57825f22b4bfe/refiner). This port uses the [MediaPipe Face Landmarker model](https://developers.google.com/edge/mediapipe/solutions/vision/face_landmarker). The bundled Apache 2.0 license is in `face_mesh_license.txt`.

```text
7f2143304e05dc576db7df8067b866f3cc533449a051caa966de36d1019773d7  face_mesh.param
4e5e83e2a70a70bd7da5cccf7b221596957c3aa5a8b18500730f58a43e861563  face_mesh.bin
```
